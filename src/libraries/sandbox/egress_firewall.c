/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alrios/sandbox/egress_firewall.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int append_fmt(char *buf, size_t buf_size, size_t *pos, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

static int append_fmt(char *buf, size_t buf_size, size_t *pos, const char *fmt, ...) {
    if (!buf || !pos || *pos >= buf_size) {
        return -1;
    }
    size_t rem = buf_size - *pos;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, rem, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= rem) {
        return -1;
    }
    *pos += (size_t)n;
    return 0;
}

static int parse_ipv4_cidr(const char *target, uint32_t *out_net_host_order, uint8_t *out_prefix) {
    if (!target || target[0] == '\0') {
        return -1;
    }
    char ip_part[64];
    const char *slash = strchr(target, '/');
    uint8_t prefix = 32U;

    if (slash) {
        size_t ip_len = (size_t)(slash - target);
        if (ip_len == 0 || ip_len >= sizeof(ip_part)) {
            return -1;
        }
        memcpy(ip_part, target, ip_len);
        ip_part[ip_len] = '\0';

        const char *pstr = slash + 1;
        if (*pstr == '\0') {
            return -1;
        }
        unsigned long pval = 0;
        for (const char *c = pstr; *c; c++) {
            if (!isdigit((unsigned char)*c)) {
                return -1;
            }
            pval = pval * 10UL + (unsigned long)(*c - '0');
            if (pval > 32UL) {
                return -1;
            }
        }
        prefix = (uint8_t)pval;
    } else {
        size_t len = strlen(target);
        if (len >= sizeof(ip_part)) {
            return -1;
        }
        memcpy(ip_part, target, len + 1);
    }

    struct in_addr addr;
    if (inet_pton(AF_INET, ip_part, &addr) != 1) {
        return -1;
    }

    if (out_net_host_order) {
        *out_net_host_order = ntohl(addr.s_addr);
    }
    if (out_prefix) {
        *out_prefix = prefix;
    }
    return 0;
}

static int is_valid_hostname(const char *host) {
    if (!host || host[0] == '\0') {
        return 0;
    }
    size_t len = strlen(host);
    if (len > 253U) {
        return 0;
    }
    if (host[0] == '.' || host[0] == '-' || host[len - 1] == '-' || host[len - 1] == '.') {
        return 0;
    }

    size_t label_len = 0;
    int has_alpha = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)host[i];
        if (c == '.') {
            if (label_len == 0 || label_len > 63U) {
                return 0;
            }
            label_len = 0;
        } else if (isalnum(c) || c == '-') {
            if (isalpha(c)) {
                has_alpha = 1;
            }
            label_len++;
            if (label_len > 63U) {
                return 0;
            }
        } else {
            return 0;
        }
    }
    if (label_len == 0 || !has_alpha) {
        return 0;
    }
    return 1;
}

static int is_valid_target(const char *target) {
    if (!target || target[0] == '\0') {
        return 0;
    }
    if (parse_ipv4_cidr(target, NULL, NULL) == 0) {
        return 1;
    }
    return is_valid_hostname(target);
}

int alrios_egress_policy_init(alrios_egress_policy_t *policy, uint32_t app_uid, int allow_loopback) {
    if (!policy || app_uid == 0U) {
        return -1;
    }
    memset(policy, 0, sizeof(*policy));
    policy->struct_version = ALRIOS_EGRESS_POLICY_VERSION;
    policy->struct_size = (uint32_t)sizeof(*policy);
    policy->app_uid = app_uid;
    policy->allow_loopback = allow_loopback ? 1 : 0;
    policy->allow_dns = 0;
    policy->rule_count = 0;
    return 0;
}

int alrios_egress_policy_add_rule(
    alrios_egress_policy_t *policy,
    const char *target,
    uint16_t port,
    uint8_t proto
) {
    if (!policy || !target || port == 0U) {
        return -1;
    }
    if (policy->struct_version != ALRIOS_EGRESS_POLICY_VERSION ||
        policy->struct_size != sizeof(*policy)) {
        return -1;
    }
    if (proto != ALRIOS_EGRESS_PROTO_TCP && proto != ALRIOS_EGRESS_PROTO_UDP) {
        return -1;
    }
    if (policy->rule_count >= ALRIOS_EGRESS_MAX_RULES) {
        return -1;
    }
    if (!is_valid_target(target)) {
        return -1;
    }

    alrios_egress_rule_t *r = &policy->rules[policy->rule_count];
    memset(r, 0, sizeof(*r));
    r->struct_version = ALRIOS_EGRESS_RULE_VERSION;
    r->struct_size = (uint32_t)sizeof(*r);
    int n = snprintf(r->target, sizeof(r->target), "%s", target);
    if (n < 0 || (size_t)n >= sizeof(r->target)) {
        memset(r, 0, sizeof(*r));
        return -1;
    }
    r->port = port;
    r->proto = proto;

    if (parse_ipv4_cidr(target, NULL, NULL) != 0) {
        policy->allow_dns = 1;
    }

    policy->rule_count++;
    return 0;
}

int alrios_egress_validate_policy(const alrios_egress_policy_t *policy) {
    if (!policy) {
        return -1;
    }
    if (policy->struct_version != ALRIOS_EGRESS_POLICY_VERSION ||
        policy->struct_size != sizeof(*policy)) {
        return -1;
    }
    if (policy->app_uid == 0U) {
        return -1; /* Fail-closed: never apply egress drop to root UID 0 */
    }
    if (policy->rule_count > ALRIOS_EGRESS_MAX_RULES) {
        return -1;
    }

    for (size_t i = 0; i < policy->rule_count; i++) {
        const alrios_egress_rule_t *r = &policy->rules[i];
        if (r->struct_version != ALRIOS_EGRESS_RULE_VERSION ||
            r->struct_size != sizeof(*r)) {
            return -1;
        }
        if (r->port == 0U) {
            return -1;
        }
        if (r->proto != ALRIOS_EGRESS_PROTO_TCP && r->proto != ALRIOS_EGRESS_PROTO_UDP) {
            return -1;
        }
        if (!is_valid_target(r->target)) {
            return -1;
        }
    }
    return 0;
}

int alrios_egress_build_nft_script(
    const alrios_egress_policy_t *policy,
    char *out_buf,
    size_t out_size,
    size_t *out_len
) {
    if (alrios_egress_validate_policy(policy) != 0 || !out_buf || out_size == 0U) {
        return -1;
    }

    size_t pos = 0;
    if (append_fmt(out_buf, out_size, &pos,
                   "add table inet alrios_egress\n"
                   "add chain inet alrios_egress output { type filter hook output priority 0; policy accept; }\n"
                   "add chain inet alrios_egress app_uid_%u\n"
                   "flush chain inet alrios_egress app_uid_%u\n",
                   policy->app_uid, policy->app_uid) != 0) {
        return -1;
    }

    if (policy->allow_loopback) {
        if (append_fmt(out_buf, out_size, &pos,
                       "add rule inet alrios_egress app_uid_%u oifname \"lo\" accept\n",
                       policy->app_uid) != 0) {
            return -1;
        }
    }

    if (append_fmt(out_buf, out_size, &pos,
                   "add rule inet alrios_egress app_uid_%u ct state established,related accept\n",
                   policy->app_uid) != 0) {
        return -1;
    }

    if (policy->allow_dns && policy->rule_count > 0U) {
        if (append_fmt(out_buf, out_size, &pos,
                       "add rule inet alrios_egress app_uid_%u udp dport 53 accept\n"
                       "add rule inet alrios_egress app_uid_%u tcp dport 53 accept\n",
                       policy->app_uid, policy->app_uid) != 0) {
            return -1;
        }
    }

    for (size_t i = 0; i < policy->rule_count; i++) {
        const alrios_egress_rule_t *r = &policy->rules[i];
        const char *proto_str = (r->proto == ALRIOS_EGRESS_PROTO_UDP) ? "udp" : "tcp";

        if (parse_ipv4_cidr(r->target, NULL, NULL) == 0) {
            if (append_fmt(out_buf, out_size, &pos,
                           "add rule inet alrios_egress app_uid_%u ip daddr %s %s dport %u accept\n",
                           policy->app_uid, r->target, proto_str, (unsigned)r->port) != 0) {
                return -1;
            }
        } else {
            /* Resolve hostname to IPv4 addresses; fail-closed if unresolvable */
            struct addrinfo hints;
            memset(&hints, 0, sizeof(hints));
            hints.ai_family = AF_INET;
            hints.ai_socktype = (r->proto == ALRIOS_EGRESS_PROTO_UDP) ? SOCK_DGRAM : SOCK_STREAM;

            struct addrinfo *res = NULL;
            if (getaddrinfo(r->target, NULL, &hints, &res) != 0 || !res) {
                return -1;
            }

            int emitted = 0;
            for (struct addrinfo *it = res; it != NULL; it = it->ai_next) {
                if (it->ai_family != AF_INET || !it->ai_addr) {
                    continue;
                }
                const struct sockaddr_in *sin = (const struct sockaddr_in *)it->ai_addr;
                char ip_str[INET_ADDRSTRLEN];
                if (!inet_ntop(AF_INET, &sin->sin_addr, ip_str, sizeof(ip_str))) {
                    continue;
                }
                if (append_fmt(out_buf, out_size, &pos,
                               "add rule inet alrios_egress app_uid_%u ip daddr %s %s dport %u accept\n",
                               policy->app_uid, ip_str, proto_str, (unsigned)r->port) != 0) {
                    freeaddrinfo(res);
                    return -1;
                }
                emitted++;
            }
            freeaddrinfo(res);
            if (emitted == 0) {
                return -1;
            }
        }
    }

    /* Mandatory default-deny rule */
    if (append_fmt(out_buf, out_size, &pos,
                   "add rule inet alrios_egress app_uid_%u drop\n"
                   "add rule inet alrios_egress output meta skuid %u jump app_uid_%u\n",
                   policy->app_uid, policy->app_uid, policy->app_uid) != 0) {
        return -1;
    }

    if (out_len) {
        *out_len = pos;
    }
    return 0;
}

static int run_nft_script(const char *script, size_t script_len) {
    if (!script || script_len == 0U) {
        return -1;
    }

    const char *nft_path = "/usr/sbin/nft";
    if (access(nft_path, X_OK) != 0) {
        nft_path = "/sbin/nft";
        if (access(nft_path, X_OK) != 0) {
            return -ENOENT;
        }
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        return -errno;
    }

    pid_t pid = fork();
    if (pid < 0) {
        int saved = errno;
        close(pipefd[0]);
        close(pipefd[1]);
        return -saved;
    }

    if (pid == 0) {
        if (dup2(pipefd[0], STDIN_FILENO) < 0) {
            _exit(127);
        }
        close(pipefd[0]);
        close(pipefd[1]);

        char *const argv[] = { (char *)nft_path, "-f", "-", NULL };
        char *const envp[] = { "PATH=/usr/sbin:/sbin:/usr/bin:/bin", NULL };
        execve(nft_path, argv, envp);
        _exit(127);
    }

    close(pipefd[0]);
    size_t written = 0;
    while (written < script_len) {
        ssize_t n = write(pipefd[1], script + written, script_len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        written += (size_t)n;
    }
    close(pipefd[1]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -errno;
        }
    }

    if (written != script_len) {
        return -EIO;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return -EPERM;
    }
    return 0;
}

int alrios_egress_apply_policy(const alrios_egress_policy_t *policy) {
    char script[16384];
    size_t script_len = 0;
    if (alrios_egress_build_nft_script(policy, script, sizeof(script), &script_len) != 0) {
        return -1;
    }
    return run_nft_script(script, script_len);
}

int alrios_egress_remove_uid(uint32_t app_uid) {
    if (app_uid == 0U) {
        return -1;
    }
    char script[512];
    int n = snprintf(script, sizeof(script),
                     "flush chain inet alrios_egress app_uid_%u\n",
                     app_uid);
    if (n < 0 || (size_t)n >= sizeof(script)) {
        return -1;
    }
    return run_nft_script(script, (size_t)n);
}

int alrios_egress_is_destination_allowed(
    const alrios_egress_policy_t *policy,
    const char *dst_ip,
    uint16_t port,
    uint8_t proto
) {
    if (alrios_egress_validate_policy(policy) != 0 || !dst_ip || port == 0U) {
        return -1;
    }
    if (proto != ALRIOS_EGRESS_PROTO_TCP && proto != ALRIOS_EGRESS_PROTO_UDP) {
        return -1;
    }

    struct in_addr dst_addr;
    if (inet_pton(AF_INET, dst_ip, &dst_addr) != 1) {
        return -1;
    }
    uint32_t dst_host = ntohl(dst_addr.s_addr);

    /* Loopback 127.0.0.0/8 */
    if (policy->allow_loopback && ((dst_host & 0xFF000000U) == 0x7F000000U)) {
        return 1;
    }

    for (size_t i = 0; i < policy->rule_count; i++) {
        const alrios_egress_rule_t *r = &policy->rules[i];
        if (r->port != port || r->proto != proto) {
            continue;
        }
        uint32_t net = 0;
        uint8_t prefix = 0;
        if (parse_ipv4_cidr(r->target, &net, &prefix) == 0) {
            uint32_t mask = (prefix == 0U) ? 0U : (0xFFFFFFFFU << (32U - prefix));
            if ((dst_host & mask) == (net & mask)) {
                return 1;
            }
        }
    }

    return 0; /* Default-deny */
}
