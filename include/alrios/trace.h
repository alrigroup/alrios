/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_TRACE_H
#define ALRIOS_TRACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AR_TRACE_ID_HEX_LEN 32U
#define AR_TRACE_ID_BUF_LEN 33U
#define AR_TRACE_HEADER_NAME "X-ALRI-Trace-ID"

/* Generates a 128-bit CSPRNG hex trace ID (32 lowercase hex chars + NUL). */
int alrios_trace_id_generate(char out_hex[AR_TRACE_ID_BUF_LEN]);

/* Returns 1 if trace_id is exactly 32 hex characters, 0 otherwise (prevents log spoofing). */
int alrios_trace_id_is_valid(const char *trace_id);

/*
 * Formats "X-ALRI-Trace-ID: <32_hex>\r\n" into out_hdr.
 * Returns 0 on success, -1 on invalid trace_id or buffer too small.
 */
int alrios_trace_id_format_header(const char *trace_id, char *out_hdr, size_t out_sz);

/* Thread-local current trace ID propagation helpers. */
int         alrios_trace_set_current(const char *trace_id);
const char *alrios_trace_get_current(void);
void        alrios_trace_clear_current(void);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_TRACE_H */
