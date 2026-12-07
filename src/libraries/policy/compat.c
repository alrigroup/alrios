/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/compat.h"

#include <stdio.h>
#include <string.h>

#define ALRIOS_COMPAT_STRUCT_VER 1U

void alrios_compat_registry_init(alrios_compat_registry_t *reg) {
    if (!reg) return;
    memset(reg, 0, sizeof(*reg));
    reg->struct_version = ALRIOS_COMPAT_STRUCT_VER;
    reg->struct_size = (uint32_t)sizeof(*reg);
}

int alrios_compat_register_shim(
    alrios_compat_registry_t *reg,
    const char *route,
    uint32_t target_spec_version,
    int is_security_critical,
    alrios_compat_shim_fn handler
) {
    if (!ALRIOS_ABI_CHECK(reg, ALRIOS_COMPAT_STRUCT_VER) || !route || !route[0] || !handler) {
        return -1;
    }
    if (target_spec_version < ALRIOS_SPEC_VERSION_V3) {
        return -1;
    }
    if (strlen(route) >= ALRIOS_COMPAT_ROUTE_MAX) {
        return -1;
    }
    if (reg->count >= ALRIOS_COMPAT_MAX_SHIMS) {
        return -1;
    }

    alrios_compat_shim_entry_t *e = &reg->entries[reg->count];
    memset(e, 0, sizeof(*e));
    e->struct_version = ALRIOS_COMPAT_STRUCT_VER;
    e->struct_size = (uint32_t)sizeof(*e);
    int n = snprintf(e->route, sizeof(e->route), "%s", route);
    if (n < 0 || (size_t)n >= sizeof(e->route)) {
        memset(e, 0, sizeof(*e));
        return -1;
    }
    e->target_spec_version = target_spec_version;
    e->is_security_critical = is_security_critical ? 1 : 0;
    e->handler = handler;
    reg->count++;
    return 0;
}

alrios_compat_decision_t alrios_compat_evaluate(
    uint32_t target_spec_version,
    uint32_t current_spec_version,
    int is_security_critical
) {
    if (target_spec_version < ALRIOS_SPEC_VERSION_V3 ||
        target_spec_version > current_spec_version) {
        return ALRIOS_COMPAT_DENY;
    }
    if (target_spec_version == current_spec_version) {
        return ALRIOS_COMPAT_NATIVE;
    }
    if (is_security_critical) {
        return ALRIOS_COMPAT_DENY; /* Never keep insecure legacy behavior */
    }
    return ALRIOS_COMPAT_USE_SHIM;
}

int alrios_compat_dispatch(
    const alrios_compat_registry_t *reg,
    const char *route,
    uint32_t target_spec_version,
    const void *in_req,
    void *out_resp
) {
    if (!ALRIOS_ABI_CHECK(reg, ALRIOS_COMPAT_STRUCT_VER) || !route || !route[0]) {
        return -1;
    }
    if (reg->count > ALRIOS_COMPAT_MAX_SHIMS) {
        return -1;
    }

    for (size_t i = 0; i < reg->count; i++) {
        const alrios_compat_shim_entry_t *e = &reg->entries[i];
        if (!ALRIOS_ABI_CHECK(e, ALRIOS_COMPAT_STRUCT_VER)) {
            return -1;
        }
        if (e->target_spec_version == target_spec_version &&
            strcmp(e->route, route) == 0) {
            if (e->is_security_critical) {
                return -1; /* Fail-closed: security-critical legacy shim forbidden */
            }
            return e->handler ? e->handler(in_req, out_resp) : -1;
        }
    }
    return -1;
}
