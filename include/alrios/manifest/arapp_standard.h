/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_ARAPP_STANDARD_H
#define ALRIOS_ARAPP_STANDARD_H

#include "arapp_parser.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if rel_path is a forbidden artifact (.env, .db, .key, .pem, .git, loose source, etc.). */
int alrios_arapp_is_forbidden_artifact(const char *rel_path);

/*
 * Validates that every file in payload_files is either the compiled entrypoint/bin
 * or explicitly listed in m->assets[], and is NOT a forbidden artifact.
 * Fail-closed for spec_version >= 3.
 */
int alrios_arapp_validate_allowlist(
    const ar_app_manifest_t *m,
    const char *const *payload_files,
    size_t file_count,
    char *err_buf,
    size_t err_size
);

/*
 * Requires <app>.arappmanifest and <app>.arappmake in project_dir when spec_version >= 3.
 */
int alrios_arapp_validate_layout(
    const char *project_dir,
    const char *app_name,
    int spec_version,
    char *err_buf,
    size_t err_size
);

/*
 * Verifies every entry in <app>.arlock (`<64_hex_sha256>  <rel_path>`) against files
 * under base_dir using O_RDONLY | O_NOFOLLOW | O_CLOEXEC and CRYPTO_memcmp.
 */
int alrios_arlock_verify_file(
    const char *arlock_path,
    const char *base_dir,
    char *err_buf,
    size_t err_size
);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_ARAPP_STANDARD_H */
