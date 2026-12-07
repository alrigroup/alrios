/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_COMPAT_H
#define ALRIOS_COMPAT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALRIOS_SPEC_VERSION_V3      3U
#define ALRIOS_SPEC_VERSION_CURRENT 3U
#define ALRIOS_COMPAT_MAX_SHIMS     32U
#define ALRIOS_COMPAT_ROUTE_MAX     128U

#define ALRIOS_ABI_CHECK(ptr, expected_ver) \
    ((ptr) != NULL && \
     (ptr)->struct_version == (expected_ver) && \
     (ptr)->struct_size == sizeof(*(ptr)))

typedef enum alrios_compat_decision {
    ALRIOS_COMPAT_NATIVE = 0,
    ALRIOS_COMPAT_USE_SHIM = 1,
    ALRIOS_COMPAT_DENY = -1
} alrios_compat_decision_t;

typedef int (*alrios_compat_shim_fn)(const void *in_req, void *out_resp);

typedef struct alrios_compat_shim_entry {
    uint32_t              struct_version;
    uint32_t              struct_size;
    char                  route[ALRIOS_COMPAT_ROUTE_MAX];
    uint32_t              target_spec_version;
    int                   is_security_critical; /* 1 = legacy behavior blocked even with shim */
    alrios_compat_shim_fn handler;
} alrios_compat_shim_entry_t;

typedef struct alrios_compat_registry {
    uint32_t                   struct_version;
    uint32_t                   struct_size;
    size_t                     count;
    alrios_compat_shim_entry_t entries[ALRIOS_COMPAT_MAX_SHIMS];
} alrios_compat_registry_t;

void alrios_compat_registry_init(alrios_compat_registry_t *reg);

int alrios_compat_register_shim(
    alrios_compat_registry_t *reg,
    const char *route,
    uint32_t target_spec_version,
    int is_security_critical,
    alrios_compat_shim_fn handler
);

/*
 * Evaluates compatibility for an app targeting target_spec_version against
 * current_spec_version. Security-critical changes never allow insecure legacy shims.
 */
alrios_compat_decision_t alrios_compat_evaluate(
    uint32_t target_spec_version,
    uint32_t current_spec_version,
    int is_security_critical
);

int alrios_compat_dispatch(
    const alrios_compat_registry_t *reg,
    const char *route,
    uint32_t target_spec_version,
    const void *in_req,
    void *out_resp
);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_COMPAT_H */
