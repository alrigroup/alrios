/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#include "arapp_parser.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#ifdef _WIN32
    #include <windows.h>
#else
    #include <unistd.h>
    #include <sys/utsname.h>
#endif

void ar_platform_detect(char *out, int max) {
#ifdef _WIN32
    (void)snprintf(out, max, "windows");
#else
    struct utsname u;
    if (uname(&u) == 0) {
        const char *mach = u.machine;
        if (strcmp(mach, "x86_64") == 0 || strcmp(mach, "amd64") == 0)
            snprintf(out, max, "linux-x64");
        else if (strcmp(mach, "aarch64") == 0 || strcmp(mach, "arm64") == 0)
            snprintf(out, max, "linux-arm64");
        else
            snprintf(out, max, "linux-%s", mach);
    } else {
        snprintf(out, max, "linux-unknown");
    }
#endif
}

static const char *skip_ws(const char *p) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

static const char *parse_string(const char *p, char *out, int max) {
    p = skip_ws(p);
    if (!p || *p != '"') return NULL;
    p++;
    const char *start = p;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            if (!*p) return NULL;
        }
        p++;
    }
    if (*p != '"') return NULL;
    int len = (int)(p - start);
    if (len >= max) len = max - 1;
    memcpy(out, start, len);
    out[len] = '\0';
    return p + 1;
}

static const char *skip_value(const char *p) {
    p = skip_ws(p);
    if (!p || !*p) return NULL;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (*p == '\\') {
                p++;
                if (!*p) return NULL;
            }
            p++;
        }
        if (*p == '"') p++;
        return p;
    }
    if (*p == '{' || *p == '[') {
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\') {
                        p++;
                        if (!*p) return NULL;
                    }
                    p++;
                }
                if (*p == '"') p++;
                continue;
            }
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') depth--;
            if (depth > 0) p++;
        }
        if (depth > 0) return NULL;
        p++;
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && *p != '\n')
        p++;
    return p;
}

static const char *parse_bool(const char *p, int *out) {
    p = skip_ws(p);
    if (*p == 't' || *p == 'T') {
        *out = 1;
        /* skip "true" */
        while (*p && *p != ',' && *p != '}' && *p != ']' && *p != '\n')
            p++;
    } else if (*p == 'f' || *p == 'F') {
        *out = 0;
        while (*p && *p != ',' && *p != '}' && *p != ']' && *p != '\n')
            p++;
    } else if (*p == '1') {
        *out = 1;
        p++;
    } else if (*p == '0') {
        *out = 0;
        p++;
    }
    return p;
}

static int parse_port_strict(const char *s, unsigned short *out_port) {
    if (!s || !*s || !out_port) return -1;
    unsigned long val = 0;
    for (const char *c = s; *c; c++) {
        if (!isdigit((unsigned char)*c)) return -1;
        val = val * 10UL + (unsigned long)(*c - '0');
        if (val > 65535UL) return -1;
    }
    if (val == 0UL) return -1;
    *out_port = (unsigned short)val;
    return 0;
}

static int is_valid_net_host_token(const char *host) {
    if (!host || host[0] == '\0') return 0;
    size_t len = strlen(host);
    if (len >= AR_NET_HOST_MAX) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)host[i];
        if (!(isalnum(c) || c == '.' || c == '-' || c == '/')) {
            return 0;
        }
    }
    return 1;
}

static int parse_net_permission_token(const char *token, ar_app_manifest_t *out) {
    if (!token || !out) return -1;
    if (strncmp(token, "net:outbound:", 13) == 0) {
        if (out->net_rule_count >= AR_MAX_NET_RULES) return -1;
        const char *spec = token + 13;
        const char *colon = strrchr(spec, ':');
        if (!colon || colon == spec || *(colon + 1) == '\0') return -1;

        size_t host_len = (size_t)(colon - spec);
        if (host_len == 0 || host_len >= AR_NET_HOST_MAX) return -1;

        ar_net_rule_t rule;
        memset(&rule, 0, sizeof(rule));
        rule.kind = AR_NET_RULE_OUTBOUND;
        memcpy(rule.host, spec, host_len);
        rule.host[host_len] = '\0';

        if (!is_valid_net_host_token(rule.host)) return -1;
        if (parse_port_strict(colon + 1, &rule.port) != 0) return -1;

        out->net_rules[out->net_rule_count++] = rule;
        return 0;
    }
    if (strncmp(token, "net:listen:", 11) == 0) {
        if (out->net_rule_count >= AR_MAX_NET_RULES) return -1;
        const char *port_str = token + 11;
        ar_net_rule_t rule;
        memset(&rule, 0, sizeof(rule));
        rule.kind = AR_NET_RULE_LISTEN;
        snprintf(rule.host, sizeof(rule.host), "127.0.0.1");
        if (parse_port_strict(port_str, &rule.port) != 0) return -1;

        out->net_rules[out->net_rule_count++] = rule;
        return 0;
    }
    if (strncmp(token, "net:", 4) == 0) {
        return -1; /* Fail-closed on unknown/malformed net: permission */
    }
    return 0; /* Non-network permission (e.g. ipc:call:ardb), ignore here */
}

int ar_manifest_parse(const char *json, ar_app_manifest_t *out) {
    if (!json || !out) return -1;

    memset(out, 0, sizeof(*out));
    out->runtime = AR_RUNTIME_UNKNOWN;

    const char *p = skip_ws(json);
    if (*p != '{') return -1;
    p++;

    while (*p) {
        p = skip_ws(p);
        if (*p == '}') break;
        if (*p == ',') { p++; continue; }

        char key[64];
        p = parse_string(p, key, sizeof(key));
        if (!p) return -1;

        p = skip_ws(p);
        if (*p != ':') return -1;
        p++;

        if (strcmp(key, "alrios_minimal_target") == 0 ||
            strcmp(key, "spec_version") == 0 ||
            strcmp(key, "target_spec_version") == 0) {
            int is_minimal = (strcmp(key, "alrios_minimal_target") == 0);
            int is_target = (strcmp(key, "target_spec_version") == 0);
            p = skip_ws(p);
            if (!p || !isdigit((unsigned char)*p)) return -1;
            long v = 0;
            while (isdigit((unsigned char)*p)) {
                v = v * 10L + (*p - '0');
                if (v > 10000L) return -1;
                p++;
            }
            if (is_minimal) {
                out->spec_version = (int)v;
                out->target_spec_version = (int)v;
            } else if (is_target) {
                out->target_spec_version = (int)v;
            } else {
                out->spec_version = (int)v;
            }
        } else if (strcmp(key, "name") == 0) {
            p = parse_string(p, out->name, AR_APP_NAME_MAX);
            if (!p) return -1;
        } else if (strcmp(key, "version") == 0) {
            p = parse_string(p, out->version, AR_APP_VERSION_MAX);
            if (!p) return -1;
        } else if (strcmp(key, "runtime") == 0) {
            char buf[AR_RUNTIME_MAX];
            p = parse_string(p, buf, AR_RUNTIME_MAX);
            if (!p) return -1;
            if (strcmp(buf, "native") == 0)
                out->runtime = AR_RUNTIME_NATIVE;
            else if (strcmp(buf, "python3") == 0)
                out->runtime = AR_RUNTIME_PYTHON3;
            else if (strcmp(buf, "node") == 0)
                out->runtime = AR_RUNTIME_NODE;
            else if (strcmp(buf, "java") == 0)
                out->runtime = AR_RUNTIME_JAVA;
            else if (strcmp(buf, "lua") == 0)
                out->runtime = AR_RUNTIME_LUA;
            else if (strcmp(buf, "ruby") == 0)
                out->runtime = AR_RUNTIME_RUBY;
            else if (strcmp(buf, "go") == 0)
                out->runtime = AR_RUNTIME_GO;
        }
        else if (strcmp(key, "entry") == 0) {
            p = parse_string(p, out->entry, AR_ENTRY_MAX);
            if (!p) return -1;
        } else if (strcmp(key, "bin") == 0) {
            p = parse_string(p, out->bin, AR_FILE_PATH_MAX);
            if (!p) return -1;
        } else if (strcmp(key, "is_runtime") == 0) {
            p = parse_bool(p, &out->is_runtime);
            if (!p) return -1;
        }
        else if (strcmp(key, "requires") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                char *req = out->requires[out->requires_count];
                p = parse_string(p, req, AR_REQUIRE_MAX);
                if (!p) return -1;
                if (req[0])
                    out->requires_count++;
                if (out->requires_count >= AR_MAX_REQUIRES) break;
            }
        }
        else if (strcmp(key, "secrets") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                if (out->secret_count >= AR_MAX_SECRETS) {
                    p = skip_value(p);
                    if (!p) return -1;
                    continue;
                }
                char *sec = out->secrets[out->secret_count];
                p = parse_string(p, sec, AR_SECRET_KEY_MAX);
                if (!p) return -1;
                if (sec[0])
                    out->secret_count++;
            }
        }
        else if (strcmp(key, "permissions") == 0 || strcmp(key, "network") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                char perm[320];
                p = parse_string(p, perm, sizeof(perm));
                if (!p) return -1;
                if (parse_net_permission_token(perm, out) != 0) {
                    return -1;
                }
                if (strncmp(perm, "ipc:call:", 9) == 0 && perm[9] != '\0') {
                    if (out->ipc_call_count >= AR_MAX_IPC_CALLS) return -1;
                    int sn = snprintf(out->ipc_calls[out->ipc_call_count], AR_IPC_SERVICE_MAX, "%s", perm + 9);
                    if (sn < 0 || sn >= AR_IPC_SERVICE_MAX) return -1;
                    out->ipc_call_count++;
                }
            }
        }
        else if (strcmp(key, "platforms") == 0) {
            p = skip_ws(p);
            if (!p) return -1;
            if (*p == '{') {
                int depth = 1;
                const char *start = p;
                p++;
                while (*p && depth > 0) {
                    if (*p == '"') {
                        p++;
                        while (*p && *p != '"') {
                            if (*p == '\\') {
                                p++;
                                if (!*p) return -1;
                            }
                            p++;
                        }
                        if (*p == '"') p++;
                        continue;
                    }
                    if (*p == '{') depth++;
                    else if (*p == '}') depth--;
                    if (depth > 0) p++;
                }
                if (depth > 0 || !*p) return -1;
                p++;
                int len = (int)(p - start);
                if (len >= AR_PLATFORM_RAW_MAX)
                    len = AR_PLATFORM_RAW_MAX - 1;
                memcpy(out->platforms_raw, start, len);
                out->platforms_raw[len] = '\0';
            } else {
                p = skip_value(p);
            }
        }
        else if (strcmp(key, "files") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                char *file = out->files[out->file_count];
                p = parse_string(p, file, AR_FILE_PATH_MAX);
                if (!p) return -1;
                if (file[0])
                    out->file_count++;
                if (out->file_count >= AR_MAX_FILES) break;
            }
        }
        else if (strcmp(key, "assets") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                if (out->asset_count >= AR_MAX_FILES) {
                    p = skip_value(p);
                    if (!p) return -1;
                    continue;
                }
                char *asset = out->assets[out->asset_count];
                p = parse_string(p, asset, AR_FILE_PATH_MAX);
                if (!p) return -1;
                if (asset[0])
                    out->asset_count++;
            }
        }
        else if (strcmp(key, "files_windows") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                char *file = out->files_windows[out->files_windows_count];
                p = parse_string(p, file, AR_FILE_PATH_MAX);
                if (!p) return -1;
                if (file[0])
                    out->files_windows_count++;
                if (out->files_windows_count >= AR_MAX_FILES) break;
            }
        }
        else if (strcmp(key, "files_linux") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }
                char *file = out->files_linux[out->files_linux_count];
                p = parse_string(p, file, AR_FILE_PATH_MAX);
                if (!p) return -1;
                if (file[0])
                    out->files_linux_count++;
                if (out->files_linux_count >= AR_MAX_FILES) break;
            }
        }
        else if (strcmp(key, "services") == 0) {
            p = skip_ws(p);
            if (!p || *p != '[') return -1;
            p++;
            while (*p) {
                p = skip_ws(p);
                if (!p) return -1;
                if (*p == ']') { p++; break; }
                if (*p == ',') { p++; continue; }

                if (*p != '{') return -1;
                p++;
                ar_service_def_t *svc = &out->services[out->service_count];
                memset(svc, 0, sizeof(*svc));

                while (*p) {
                    p = skip_ws(p);
                    if (!p) return -1;
                    if (*p == '}') { p++; break; }
                    if (*p == ',') { p++; continue; }

                    char sk[64];
                    p = parse_string(p, sk, sizeof(sk));
                    if (!p) return -1;
                    p = skip_ws(p);
                    if (!p || *p != ':') return -1;
                    p++;

                    if (strcmp(sk, "name") == 0)
                        p = parse_string(p, svc->name, AR_SERVICE_NAME_MAX);
                    else if (strcmp(sk, "entry") == 0)
                        p = parse_string(p, svc->entry, AR_ENTRY_MAX);
                    else
                        p = skip_value(p);
                    if (!p) return -1;
                }

                if (svc->name[0])
                    out->service_count++;
                if (out->service_count >= AR_APP_MAX_SERVICES) break;
            }
        }
        else if (strcmp(key, "build") == 0) {
            p = skip_ws(p);
            if (*p == '{') {
                p++;
                while (*p) {
                    p = skip_ws(p);
                    if (*p == '}') { p++; break; }
                    if (*p == ',') { p++; continue; }
                    char bk[64];
                    p = parse_string(p, bk, sizeof(bk));
                    if (!p) return -1;
                    p = skip_ws(p);
                    if (*p != ':') return -1;
                    p++;
                    p = skip_ws(p);

                    if (strcmp(bk, "command") == 0) {
                        /* Legado: build.command */
                        p = parse_string(p, out->build.command, sizeof(out->build.command));
                        if (!p) return -1;
                    } else if (strcmp(bk, "staging") == 0) {
                        p = parse_string(p, out->build.staging, sizeof(out->build.staging));
                        if (!p) return -1;

                    } else if (strcmp(bk, "cleanup") == 0) {
                        /* build.cleanup: array de strings */
                        if (*p == '[') {
                            p++;
                            while (*p && out->build.cleanup_count < AR_BUILD_CLEANUP_MAX) {
                                p = skip_ws(p);
                                if (*p == ']') { p++; break; }
                                if (*p == ',') { p++; continue; }
                                p = parse_string(p, out->build.cleanup[out->build.cleanup_count],
                                                 AR_BUILD_CLEANUP_PATH);
                                if (!p) return -1;
                                out->build.cleanup_count++;
                            }
                        } else {
                            p = skip_value(p);
                        }

                    } else if (strcmp(bk, "steps") == 0) {
                        /* build.steps: array de { name, cmd, cwd } */
                        if (*p == '[') {
                            p++;
                            while (*p && out->build.step_count < AR_BUILD_MAX_STEPS) {
                                p = skip_ws(p);
                                if (*p == ']') { p++; break; }
                                if (*p == ',') { p++; continue; }
                                if (*p != '{') { p = skip_value(p); continue; }
                                p++;
                                ar_build_step_t *step = &out->build.steps[out->build.step_count];
                                while (*p) {
                                    p = skip_ws(p);
                                    if (*p == '}') { p++; break; }
                                    if (*p == ',') { p++; continue; }
                                    char sk[64];
                                    p = parse_string(p, sk, sizeof(sk));
                                    if (!p) return -1;
                                    p = skip_ws(p);
                                    if (*p != ':') return -1;
                                    p++;
                                    if (strcmp(sk, "name") == 0)
                                        p = parse_string(p, step->name, sizeof(step->name));
                                    else if (strcmp(sk, "cmd") == 0)
                                        p = parse_string(p, step->cmd, sizeof(step->cmd));
                                    else if (strcmp(sk, "cwd") == 0)
                                        p = parse_string(p, step->cwd, sizeof(step->cwd));
                                    else
                                        p = skip_value(p);
                                    if (!p) return -1;
                                }
                                if (step->cmd[0])
                                    out->build.step_count++;
                            }
                        } else {
                            p = skip_value(p);
                        }

                    } else {
                        p = skip_value(p);
                    }

                    if (!p) return -1;
                }
            } else {
                p = skip_value(p);
            }
        }
        else {
            p = skip_value(p);
        }
        if (!p) return -1;
    }

    return 0;
}

int ar_manifest_get_platform_entry(const ar_app_manifest_t *m,
                                        const char *platform,
                                        char *out, int max) {
    if (!m || !m->platforms_raw[0] || !platform || !out) return -1;

    const char *p = m->platforms_raw;
    if (*p != '{') return -1;
    p++;

    while (*p) {
        p = skip_ws(p);
        if (*p == '}') break;
        if (*p == ',') { p++; continue; }

        char key[64];
        p = parse_string(p, key, sizeof(key));
        if (!p) return -1;
        p = skip_ws(p);
        if (*p != ':') return -1;
        p++;

        p = skip_ws(p);
        if (*p == '{') {
            p++;
            /* parse entry field inside platform object */
            char entry_val[AR_ENTRY_MAX] = {0};
            while (*p) {
                p = skip_ws(p);
                if (*p == '}') { p++; break; }
                if (*p == ',') { p++; continue; }

                char sk[64];
                p = parse_string(p, sk, sizeof(sk));
                if (!p) return -1;
                p = skip_ws(p);
                if (*p != ':') return -1;
                p++;

                if (strcmp(sk, "entry") == 0) {
                    p = parse_string(p, entry_val, AR_ENTRY_MAX);
                } else {
                    p = skip_value(p);
                }
                if (!p) return -1;
            }

            if (strcmp(key, platform) == 0 && entry_val[0]) {
                snprintf(out, max, "%s", entry_val);
                return 0;
            }
        } else {
            p = skip_value(p);
        }
        if (!p) return -1;
    }

    return -1;
}
