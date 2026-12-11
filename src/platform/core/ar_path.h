/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#ifndef AR_PATH_H
#define AR_PATH_H

#include <stddef.h>

#define AR_PATH_MAX 16
#define AR_PATH_NAME_MAX 64
#define AR_PATH_ENTRY_MAX 1024

typedef struct {
    char name[AR_PATH_NAME_MAX];
    char path[AR_PATH_ENTRY_MAX];
} ar_path_entry_t;

int ar_path_register(const char *name, const char *full_path);
int ar_path_exists(const char *name);
const char *ar_path_find(const char *name);

/* Resolve an executable by registered app/runtime name or by PATH search.
 * Returns 0 and writes an absolute path to out on success, -1 otherwise. */
int ar_path_resolve(const char *name, char *out, size_t out_size);

#endif
