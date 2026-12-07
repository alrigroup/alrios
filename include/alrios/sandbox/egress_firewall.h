/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_SANDBOX_EGRESS_FIREWALL_H
#define ALRIOS_SANDBOX_EGRESS_FIREWALL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALRIOS_EGRESS_RULE_VERSION   1U
#define ALRIOS_EGRESS_POLICY_VERSION 1U
#define ALRIOS_EGRESS_MAX_RULES      32U
#define ALRIOS_EGRESS_TARGET_MAX     256U

#define ALRIOS_EGRESS_PROTO_TCP      6U
#define ALRIOS_EGRESS_PROTO_UDP      17U

typedef struct alrios_egress_rule {
    uint32_t struct_version;
    uint32_t struct_size;
    char     target[ALRIOS_EGRESS_TARGET_MAX]; /* IPv4, IPv4/CIDR, or validated hostname */
    uint16_t port;
    uint8_t  proto;                            /* ALRIOS_EGRESS_PROTO_TCP / UDP */
} alrios_egress_rule_t;

typedef struct alrios_egress_policy {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t app_uid;          /* Dedicated non-root UID */
    int      allow_loopback;   /* 1 = permit oifname "lo" */
    int      allow_dns;        /* 1 = permit port 53 UDP/TCP when outbound rules exist */
    size_t   rule_count;
    alrios_egress_rule_t rules[ALRIOS_EGRESS_MAX_RULES];
} alrios_egress_policy_t;

/* Initialize an empty default-deny policy for app_uid. */
int alrios_egress_policy_init(alrios_egress_policy_t *policy, uint32_t app_uid, int allow_loopback);

/* Append an outbound allowlist rule (IPv4, IPv4/CIDR, or hostname). Fail-closed on invalid input. */
int alrios_egress_policy_add_rule(
    alrios_egress_policy_t *policy,
    const char *target,
    uint16_t port,
    uint8_t proto
);

/* Validate every field of an egress policy (fail-closed). */
int alrios_egress_validate_policy(const alrios_egress_policy_t *policy);

/*
 * Generate an atomic nftables script (`table inet alrios_egress`, hook `output`,
 * `meta skuid <uid> jump app_uid_<uid>`, default-deny `drop`).
 */
int alrios_egress_build_nft_script(
    const alrios_egress_policy_t *policy,
    char *out_buf,
    size_t out_size,
    size_t *out_len
);

/* Apply the generated nftables script via fork/execve("/usr/sbin/nft", ["-f", "-"]). */
int alrios_egress_apply_policy(const alrios_egress_policy_t *policy);

/* Remove per-UID chain from table inet alrios_egress. */
int alrios_egress_remove_uid(uint32_t app_uid);

/* Deterministic userspace evaluator for IPv4 destination (exact IP or CIDR) + port + proto.
 * Returns 1 if allowed, 0 if denied, -1 on invalid input. */
int alrios_egress_is_destination_allowed(
    const alrios_egress_policy_t *policy,
    const char *dst_ip,
    uint16_t port,
    uint8_t proto
);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_SANDBOX_EGRESS_FIREWALL_H */
