/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #16 Tests: Post-v3 Backward Compatibility Layer (target_spec_version + shims)
 */

#include "alrios/compat.h"
#include "arapp_parser.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int v3_shim_handler(const void *in_req, void *out_resp) {
    const int *in_val = (const int *)in_req;
    int *out_val = (int *)out_resp;
    if (!in_val || !out_val) return -1;
    *out_val = (*in_val) + 100;
    return 0;
}

int main(void) {
    /* 1. Manifest parsing for target_spec_version */
    const char *manifest_v3 =
        "{"
        "  \"target_spec_version\": 3,"
        "  \"name\": \"arsynth\","
        "  \"version\": \"3.0.0\","
        "  \"runtime\": \"native\","
        "  \"entry\": \"arsynth\""
        "}";

    ar_app_manifest_t m;
    assert(ar_manifest_parse(manifest_v3, &m) == 0);
    assert(m.target_spec_version == 3);

    /* 2. Compatibility decision matrix */
    assert(alrios_compat_evaluate(3, 3, 0) == ALRIOS_COMPAT_NATIVE);
    assert(alrios_compat_evaluate(3, 4, 0) == ALRIOS_COMPAT_USE_SHIM);
    assert(alrios_compat_evaluate(3, 4, 1) == ALRIOS_COMPAT_DENY); /* security-critical patch */
    assert(alrios_compat_evaluate(2, 3, 0) == ALRIOS_COMPAT_DENY); /* pre-v3 rejected */
    assert(alrios_compat_evaluate(5, 4, 0) == ALRIOS_COMPAT_DENY); /* future spec rejected */

    /* 3. Shim registry + ABI struct validation + dispatch */
    alrios_compat_registry_t reg;
    alrios_compat_registry_init(&reg);

    assert(alrios_compat_register_shim(&reg, "/v3/app/data", 3, 0, v3_shim_handler) == 0);
    assert(alrios_compat_register_shim(&reg, "/v3/auth/insecure", 3, 1, v3_shim_handler) == 0);

    int req = 7, resp = 0;
    assert(alrios_compat_dispatch(&reg, "/v3/app/data", 3, &req, &resp) == 0);
    assert(resp == 107);

    /* Negative: security-critical legacy shim blocked */
    assert(alrios_compat_dispatch(&reg, "/v3/auth/insecure", 3, &req, &resp) != 0);

    /* Negative: ABI struct_size mismatch rejected */
    reg.struct_size = 1U;
    assert(alrios_compat_dispatch(&reg, "/v3/app/data", 3, &req, &resp) != 0);

    printf("test_issue16_compat: ALL PASSED\n");
    return 0;
}
