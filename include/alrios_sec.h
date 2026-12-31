/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_SEC_H
#define ALRIOS_SEC_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALRIOS_SEC_OK           0
#define ALRIOS_SEC_ERR_NULL    -1
#define ALRIOS_SEC_ERR_UTF8    -2
#define ALRIOS_SEC_ERR_INVALID -3
#define ALRIOS_SEC_ERR_IO      -4
#define ALRIOS_SEC_ERR_MISMATCH -5
#define ALRIOS_SEC_ERR_BUFFER  -6
#define ALRIOS_SEC_ERR_PANIC   -7

/*
 * Validate an ALRIOS application name.
 * Allows [A-Za-z0-9._-], length 1..=63, no leading '.' or '-', no "..".
 * Returns ALRIOS_SEC_OK (0) on success, negative error code otherwise.
 */
int alrios_sec_validate_app_name(const char *name);

/*
 * Validate a manifest relative path (e.g. entrypoint or archive member).
 * Blocks '..', '.', absolute paths, backslashes, Windows drives, NUL, and control chars.
 * Returns ALRIOS_SEC_OK (0) on success, negative error code otherwise.
 */
int alrios_sec_validate_rel_path(const char *path);

/*
 * Validate a Vault secret key/filename: strict ^[A-Za-z0-9._-]+$, length 1..=63,
 * rejecting '.' and '..'.
 * Returns ALRIOS_SEC_OK (0) on success, negative error code otherwise.
 */
int alrios_sec_validate_secret_name(const char *name);

/*
 * Verify a file's SHA-256 digest against a 64-character hex string using
 * constant-time comparison.
 * Returns ALRIOS_SEC_OK (0) on match, negative error code otherwise.
 */
int alrios_sec_sha256_verify_file(const char *path, const char *expected_hex);

/*
 * Sanitize and normalize an absolute Linux Landlock root path into out_buf.
 * Rejects relative paths, '..'/'.' components, backslashes, and control chars.
 * Returns ALRIOS_SEC_OK (0) on success, negative error code otherwise.
 */
int alrios_sec_sanitize_landlock_path(const char *path, char *out_buf, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_SEC_H */
