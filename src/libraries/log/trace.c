/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/trace.h"

#include <ctype.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_THREADS__)
#define AR_THREAD_LOCAL _Thread_local
#elif defined(__GNUC__) || defined(__clang__)
#define AR_THREAD_LOCAL __thread
#else
#define AR_THREAD_LOCAL
#endif

static AR_THREAD_LOCAL char g_current_trace_id[AR_TRACE_ID_BUF_LEN];

int alrios_trace_id_generate(char out_hex[AR_TRACE_ID_BUF_LEN]) {
    if (!out_hex) return -1;

    uint8_t raw[16];
    if (RAND_bytes(raw, (int)sizeof(raw)) != 1) {
        return -1;
    }

    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(raw); i++) {
        out_hex[i * 2]     = hex[(raw[i] >> 4) & 0x0FU];
        out_hex[i * 2 + 1] = hex[raw[i] & 0x0FU];
    }
    out_hex[AR_TRACE_ID_HEX_LEN] = '\0';
    return 0;
}

int alrios_trace_id_is_valid(const char *trace_id) {
    if (!trace_id) return 0;
    size_t len = strnlen(trace_id, AR_TRACE_ID_BUF_LEN + 1U);
    if (len != AR_TRACE_ID_HEX_LEN) return 0;
    for (size_t i = 0; i < AR_TRACE_ID_HEX_LEN; i++) {
        if (!isxdigit((unsigned char)trace_id[i])) {
            return 0;
        }
    }
    return 1;
}

int alrios_trace_id_format_header(const char *trace_id, char *out_hdr, size_t out_sz) {
    if (!alrios_trace_id_is_valid(trace_id) || !out_hdr || out_sz == 0) {
        return -1;
    }
    int n = snprintf(out_hdr, out_sz, "%s: %s\r\n", AR_TRACE_HEADER_NAME, trace_id);
    if (n < 0 || (size_t)n >= out_sz) {
        return -1;
    }
    return 0;
}

int alrios_trace_set_current(const char *trace_id) {
    if (!alrios_trace_id_is_valid(trace_id)) {
        return -1;
    }
    memcpy(g_current_trace_id, trace_id, AR_TRACE_ID_BUF_LEN);
    return 0;
}

const char *alrios_trace_get_current(void) {
    return g_current_trace_id[0] ? g_current_trace_id : NULL;
}

void alrios_trace_clear_current(void) {
    memset(g_current_trace_id, 0, sizeof(g_current_trace_id));
}
