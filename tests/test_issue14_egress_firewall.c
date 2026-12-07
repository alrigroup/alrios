/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #14 Tests: Per-UID nftables Egress Firewall Allowlist
 */

#include "alrios/sandbox/egress_firewall.h"
#include "arapp_parser.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* 1. Manifest parsing: positive */
    const char *manifest_ok =
        "{"
        "  \"name\": \"arsynth\","
        "  \"version\": \"3.0.0\","
        "  \"runtime\": \"native\","
        "  \"entry\": \"arsynth\","
        "  \"permissions\": ["
        "    \"ipc:call:ardb\","
        "    \"net:outbound:162.159.135.232:443\","
        "    \"net:outbound:10.20.0.0/16:5432\","
        "    \"net:listen:8080\""
        "  ]"
        "}";

    ar_app_manifest_t m;
    assert(ar_manifest_parse(manifest_ok, &m) == 0);
    assert(m.net_rule_count == 3);
    assert(m.net_rules[0].kind == AR_NET_RULE_OUTBOUND);
    assert(strcmp(m.net_rules[0].host, "162.159.135.232") == 0);
    assert(m.net_rules[0].port == 443);
    assert(m.net_rules[1].kind == AR_NET_RULE_OUTBOUND);
    assert(strcmp(m.net_rules[1].host, "10.20.0.0/16") == 0);
    assert(m.net_rules[1].port == 5432);
    assert(m.net_rules[2].kind == AR_NET_RULE_LISTEN);
    assert(m.net_rules[2].port == 8080);

    /* 2. Manifest parsing: negative (fail-closed on injection / malformed port) */
    const char *manifest_inject =
        "{\"name\":\"evil\",\"permissions\":[\"net:outbound:1.1.1.1;accept:443\"]}";
    assert(ar_manifest_parse(manifest_inject, &m) != 0);

    const char *manifest_bad_port =
        "{\"name\":\"evil\",\"permissions\":[\"net:outbound:1.1.1.1:70000\"]}";
    assert(ar_manifest_parse(manifest_bad_port, &m) != 0);

    const char *manifest_zero_port =
        "{\"name\":\"evil\",\"permissions\":[\"net:outbound:1.1.1.1:0\"]}";
    assert(ar_manifest_parse(manifest_zero_port, &m) != 0);

    const char *manifest_unknown_net =
        "{\"name\":\"evil\",\"permissions\":[\"net:raw:any\"]}";
    assert(ar_manifest_parse(manifest_unknown_net, &m) != 0);

    /* 3. Core internal service (e.g. ardb): zero net:outbound -> default-deny external */
    alrios_egress_policy_t core_pol;
    assert(alrios_egress_policy_init(&core_pol, 0, 1) != 0); /* Root UID 0 rejected */
    assert(alrios_egress_policy_init(&core_pol, 61042, 1) == 0);

    assert(alrios_egress_is_destination_allowed(&core_pol, "1.1.1.1", 443, ALRIOS_EGRESS_PROTO_TCP) == 0);
    assert(alrios_egress_is_destination_allowed(&core_pol, "8.8.8.8", 53, ALRIOS_EGRESS_PROTO_UDP) == 0);
    assert(alrios_egress_is_destination_allowed(&core_pol, "127.0.0.1", 5432, ALRIOS_EGRESS_PROTO_TCP) == 1);

    char nft_script[8192];
    size_t nft_len = 0;
    assert(alrios_egress_build_nft_script(&core_pol, nft_script, sizeof(nft_script), &nft_len) == 0);
    assert(nft_len > 0);
    assert(strstr(nft_script, "add table inet alrios_egress") != NULL);
    assert(strstr(nft_script, "add rule inet alrios_egress app_uid_61042 drop") != NULL);
    assert(strstr(nft_script, "meta skuid 61042 jump app_uid_61042") != NULL);
    assert(strstr(nft_script, "udp dport 53 accept") == NULL);

    /* 4. App with explicit net:outbound allowlist */
    alrios_egress_policy_t app_pol;
    assert(alrios_egress_policy_init(&app_pol, 61099, 1) == 0);
    assert(alrios_egress_policy_add_rule(&app_pol, "162.159.135.232", 443, ALRIOS_EGRESS_PROTO_TCP) == 0);
    assert(alrios_egress_policy_add_rule(&app_pol, "10.20.0.0/16", 5432, ALRIOS_EGRESS_PROTO_TCP) == 0);

    /* Negative: nft/shell injection in target rejected */
    assert(alrios_egress_policy_add_rule(&app_pol, "1.1.1.1\naccept", 443, ALRIOS_EGRESS_PROTO_TCP) != 0);
    assert(alrios_egress_policy_add_rule(&app_pol, "1.1.1.1/33", 443, ALRIOS_EGRESS_PROTO_TCP) != 0);
    assert(alrios_egress_policy_add_rule(&app_pol, "1.1.1.1", 0, ALRIOS_EGRESS_PROTO_TCP) != 0);

    /* Allowed destinations */
    assert(alrios_egress_is_destination_allowed(&app_pol, "162.159.135.232", 443, ALRIOS_EGRESS_PROTO_TCP) == 1);
    assert(alrios_egress_is_destination_allowed(&app_pol, "10.20.5.10", 5432, ALRIOS_EGRESS_PROTO_TCP) == 1);

    /* Denied destinations (wrong IP, wrong port, wrong proto) */
    assert(alrios_egress_is_destination_allowed(&app_pol, "1.1.1.1", 443, ALRIOS_EGRESS_PROTO_TCP) == 0);
    assert(alrios_egress_is_destination_allowed(&app_pol, "162.159.135.232", 80, ALRIOS_EGRESS_PROTO_TCP) == 0);
    assert(alrios_egress_is_destination_allowed(&app_pol, "162.159.135.232", 443, ALRIOS_EGRESS_PROTO_UDP) == 0);
    assert(alrios_egress_is_destination_allowed(&app_pol, "10.21.0.1", 5432, ALRIOS_EGRESS_PROTO_TCP) == 0);

    assert(alrios_egress_build_nft_script(&app_pol, nft_script, sizeof(nft_script), &nft_len) == 0);
    assert(strstr(nft_script, "ip daddr 162.159.135.232 tcp dport 443 accept") != NULL);
    assert(strstr(nft_script, "ip daddr 10.20.0.0/16 tcp dport 5432 accept") != NULL);
    assert(strstr(nft_script, "add rule inet alrios_egress app_uid_61099 drop") != NULL);

    /* ABI struct validation */
    app_pol.struct_version = 999U;
    assert(alrios_egress_validate_policy(&app_pol) != 0);

    printf("test_issue14_egress_firewall: ALL PASSED\n");
    return 0;
}
