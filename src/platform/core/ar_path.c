/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#include "ar_path.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#define access _access
#define AR_PATH_SEARCH_SEP ';'
#define AR_PATH_X_OK 0
#else
#include <unistd.h>
#define AR_PATH_SEARCH_SEP ':'
#define AR_PATH_X_OK X_OK
#endif

static ar_path_entry_t entries[AR_PATH_MAX];
static int count = 0;

int ar_path_register(const char *name, const char *full_path) {
    if (count >= AR_PATH_MAX) return -1;
    strncpy(entries[count].name, name, AR_PATH_NAME_MAX - 1);
    entries[count].name[AR_PATH_NAME_MAX - 1] = '\0';
    strncpy(entries[count].path, full_path, AR_PATH_ENTRY_MAX - 1);
    entries[count].path[AR_PATH_ENTRY_MAX - 1] = '\0';
    count++;
    return 0;
}

int ar_path_exists(const char *name) {
    for (int i = 0; i < count; i++)
        if (strcmp(entries[i].name, name) == 0)
            return 1;
    return 0;
}

const char *ar_path_find(const char *name) {
    for (int i = 0; i < count; i++)
        if (strcmp(entries[i].name, name) == 0)
            return entries[i].path;
    return NULL;
}

static int executable_at(const char *path, char *out, size_t out_size) {
    struct stat st;
    size_t len;

    if (!path || path[0] == '\0') return -1;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    if (access(path, AR_PATH_X_OK) != 0) return -1;

    len = strlen(path);
    if (len >= out_size) return -1;
    memcpy(out, path, len + 1);
    return 0;
}

int ar_path_resolve(const char *name, char *out, size_t out_size) {
    const char *registered;
    const char *path_env;
    const char *cursor;

    if (!name || name[0] == '\0' || !out || out_size == 0) return -1;
    out[0] = '\0';

    /* Absolute/relative paths are used as-is. */
    if (strchr(name, '/') || strchr(name, '\\'))
        return executable_at(name, out, out_size);

    registered = ar_path_find(name);
    if (registered && executable_at(registered, out, out_size) == 0)
        return 0;

    path_env = getenv("PATH");
#ifdef _WIN32
    if (!path_env || path_env[0] == '\0')
        path_env = "C:\\Windows\\System32;C:\\Windows";
#else
    if (!path_env || path_env[0] == '\0')
        path_env = "/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin";
#endif

    cursor = path_env;
    while (cursor && *cursor) {
        const char *end = strchr(cursor, AR_PATH_SEARCH_SEP);
        size_t dir_len = end ? (size_t)(end - cursor) : strlen(cursor);
        char candidate[1024];

        if (dir_len > 0 && dir_len < sizeof(candidate)) {
            char dir[1024];
            size_t name_len = strlen(name);
            memcpy(dir, cursor, dir_len);
            dir[dir_len] = '\0';
            if (dir_len + 1 + name_len < sizeof(candidate)) {
                memcpy(candidate, dir, dir_len);
                candidate[dir_len] = '/';
                memcpy(candidate + dir_len + 1, name, name_len + 1);
                if (executable_at(candidate, out, out_size) == 0) return 0;
            }
        }

        if (!end) break;
        cursor = end + 1;
    }

    return -1;
}
