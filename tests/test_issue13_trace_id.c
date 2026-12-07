/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #13 Tests: X-ALRI-Trace-ID generation, validation, and propagation
 */

#include "alrios/trace.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    char id1[AR_TRACE_ID_BUF_LEN];
    char id2[AR_TRACE_ID_BUF_LEN];

    assert(alrios_trace_id_generate(id1) == 0);
    assert(alrios_trace_id_generate(id2) == 0);
    assert(alrios_trace_id_is_valid(id1) == 1);
    assert(alrios_trace_id_is_valid(id2) == 1);
    assert(strcmp(id1, id2) != 0);

    /* Negative: invalid / spoofed / CRLF trace IDs */
    assert(alrios_trace_id_is_valid(NULL) == 0);
    assert(alrios_trace_id_is_valid("") == 0);
    assert(alrios_trace_id_is_valid("short") == 0);
    assert(alrios_trace_id_is_valid("zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz") == 0);
    assert(alrios_trace_id_is_valid("0123456789abcdef0123456789abcde\n") == 0);

    /* Header formatting */
    char hdr[128];
    assert(alrios_trace_id_format_header(id1, hdr, sizeof(hdr)) == 0);
    assert(strncmp(hdr, "X-ALRI-Trace-ID: ", 17) == 0);
    assert(alrios_trace_id_format_header(id1, hdr, 10) != 0);

    /* Thread-local propagation */
    assert(alrios_trace_get_current() == NULL);
    assert(alrios_trace_set_current("invalid") != 0);
    assert(alrios_trace_set_current(id1) == 0);
    assert(alrios_trace_get_current() != NULL);
    assert(strcmp(alrios_trace_get_current(), id1) == 0);
    alrios_trace_clear_current();
    assert(alrios_trace_get_current() == NULL);

    printf("test_issue13_trace_id: ALL PASSED\n");
    return 0;
}
