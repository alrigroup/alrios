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

#include "alrios/manifest/arapp_aot.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int is_safe_arg_token(const char *s, int allow_abs) {
    if (!s || s[0] == '\0') return 0;
    if (s[0] == '-') return 0;
    if (!allow_abs && s[0] == '/') return 0;
    size_t len = strlen(s);
    if (len >= ALRIOS_AOT_ARG_MAX) return 0;
    if (strstr(s, "..") != NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20U || c == 0x7fU ||
            c == ';' || c == '|' || c == '&' || c == '$' || c == '`' ||
            c == '<' || c == '>') {
            return 0;
        }
    }
    return 1;
}

static int push_arg(alrios_aot_plan_t *p, const char *arg) {
    if (p->argc >= ALRIOS_AOT_MAX_ARGS - 1U) return -1;
    int n = snprintf(p->argv[p->argc], ALRIOS_AOT_ARG_MAX, "%s", arg);
    if (n < 0 || (size_t)n >= ALRIOS_AOT_ARG_MAX) return -1;
    p->argc++;
    return 0;
}

int alrios_aot_build_plan(
    ar_runtime_t runtime,
    const char *entrypoint,
    const char *out_dir,
    alrios_aot_plan_t *out_plan
) {
    if (!out_plan || !is_safe_arg_token(entrypoint, 0) || !is_safe_arg_token(out_dir, 1)) {
        return -1;
    }

    memset(out_plan, 0, sizeof(*out_plan));
    out_plan->struct_version = ALRIOS_AOT_PLAN_VERSION;
    out_plan->struct_size = (uint32_t)sizeof(*out_plan);
    out_plan->runtime = runtime;

    if (runtime == AR_RUNTIME_PYTHON3) {
        char opt_outdir[ALRIOS_AOT_ARG_MAX];
        int n = snprintf(opt_outdir, sizeof(opt_outdir), "--output-dir=%s", out_dir);
        if (n < 0 || (size_t)n >= sizeof(opt_outdir)) return -1;

        if (push_arg(out_plan, "nuitka") != 0 ||
            push_arg(out_plan, "--standalone") != 0 ||
            push_arg(out_plan, "--onefile") != 0 ||
            push_arg(out_plan, opt_outdir) != 0 ||
            push_arg(out_plan, entrypoint) != 0) {
            return -1;
        }
        int on = snprintf(out_plan->output_artifact, sizeof(out_plan->output_artifact),
                          "%s/main.bin", out_dir);
        if (on < 0 || (size_t)on >= sizeof(out_plan->output_artifact)) return -1;
        return 0;
    }

    if (runtime == AR_RUNTIME_NODE) {
        char outfile[ALRIOS_AOT_ARG_MAX];
        int n = snprintf(outfile, sizeof(outfile), "%s/bundle.cjs", out_dir);
        if (n < 0 || (size_t)n >= sizeof(outfile)) return -1;

        char opt_outfile[ALRIOS_AOT_ARG_MAX];
        int n2 = snprintf(opt_outfile, sizeof(opt_outfile), "--outfile=%s", outfile);
        if (n2 < 0 || (size_t)n2 >= sizeof(opt_outfile)) return -1;

        if (push_arg(out_plan, "esbuild") != 0 ||
            push_arg(out_plan, entrypoint) != 0 ||
            push_arg(out_plan, "--bundle") != 0 ||
            push_arg(out_plan, "--platform=node") != 0 ||
            push_arg(out_plan, opt_outfile) != 0) {
            return -1;
        }
        snprintf(out_plan->output_artifact, sizeof(out_plan->output_artifact), "%s", outfile);
        return 0;
    }

    return -1;
}

int alrios_aot_execute_plan(const alrios_aot_plan_t *plan, const char *cwd) {
    if (!plan || plan->struct_version != ALRIOS_AOT_PLAN_VERSION ||
        plan->struct_size != sizeof(*plan) || plan->argc == 0 ||
        plan->argc >= ALRIOS_AOT_MAX_ARGS) {
        return -EINVAL;
    }
    if (strcmp(plan->argv[0], "nuitka") != 0 && strcmp(plan->argv[0], "esbuild") != 0) {
        return -EPERM;
    }

    pid_t pid = fork();
    if (pid < 0) {
        return -errno;
    }
    if (pid == 0) {
        if (cwd && cwd[0] != '\0') {
            if (chdir(cwd) != 0) {
                _exit(127);
            }
        }
        char *argv_exec[ALRIOS_AOT_MAX_ARGS];
        for (size_t i = 0; i < plan->argc; i++) {
            argv_exec[i] = (char *)(uintptr_t)plan->argv[i];
        }
        argv_exec[plan->argc] = NULL;
        execvp(argv_exec[0], argv_exec);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -errno;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return -1;
    }
    return 0;
}
