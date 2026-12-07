/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_ARAPP_AOT_H
#define ALRIOS_ARAPP_AOT_H

#include "arapp_parser.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALRIOS_AOT_PLAN_VERSION 1U
#define ALRIOS_AOT_MAX_ARGS     16U
#define ALRIOS_AOT_ARG_MAX      512U

typedef struct alrios_aot_plan {
    uint32_t     struct_version;
    uint32_t     struct_size;
    ar_runtime_t runtime;
    size_t       argc;
    char         argv[ALRIOS_AOT_MAX_ARGS][ALRIOS_AOT_ARG_MAX];
    char         output_artifact[ALRIOS_AOT_ARG_MAX];
} alrios_aot_plan_t;

/*
 * Builds a validated AOT compilation argv plan without invoking a shell:
 *  - AR_RUNTIME_PYTHON3: nuitka --standalone --onefile --output-dir=<out_dir> <entry>
 *  - AR_RUNTIME_NODE:    esbuild <entry> --bundle --platform=node --outfile=<out_dir>/bundle.cjs
 * Fails closed on unsafe paths or unsupported runtime.
 */
int alrios_aot_build_plan(
    ar_runtime_t runtime,
    const char *entrypoint,
    const char *out_dir,
    alrios_aot_plan_t *out_plan
);

/* Executes a validated AOT plan via fork/execvp (no shell). */
int alrios_aot_execute_plan(const alrios_aot_plan_t *plan, const char *cwd);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_ARAPP_AOT_H */
