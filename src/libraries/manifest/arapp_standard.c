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

#include "alrios/manifest/arapp_standard.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_err(char *err_buf, size_t err_size, const char *msg) {
    if (err_buf && err_size > 0 && msg) {
        snprintf(err_buf, err_size, "%s", msg);
    }
}

static int is_safe_rel_path(const char *p) {
    if (!p || p[0] == '\0' || p[0] == '/') return 0;
    if (strchr(p, '\\') != NULL) return 0;
    const char *cur = p;
    while (*cur) {
        const char *slash = strchr(cur, '/');
        size_t len = slash ? (size_t)(slash - cur) : strlen(cur);
        if (len == 0) return 0;
        if (len == 1 && cur[0] == '.') return 0;
        if (len == 2 && cur[0] == '.' && cur[1] == '.') return 0;
        if (!slash) break;
        cur = slash + 1;
    }
    return 1;
}

static int ends_with_ci(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t xlen = strlen(suffix);
    if (slen < xlen) return 0;
    const char *tail = s + (slen - xlen);
    for (size_t i = 0; i < xlen; i++) {
        if (tolower((unsigned char)tail[i]) != tolower((unsigned char)suffix[i])) {
            return 0;
        }
    }
    return 1;
}

static int has_path_component(const char *p, const char *comp) {
    size_t clen = strlen(comp);
    const char *cur = p;
    while (*cur) {
        const char *slash = strchr(cur, '/');
        size_t len = slash ? (size_t)(slash - cur) : strlen(cur);
        if (len == clen && strncmp(cur, comp, clen) == 0) {
            return 1;
        }
        if (!slash) break;
        cur = slash + 1;
    }
    return 0;
}

int alrios_arapp_is_forbidden_artifact(const char *rel_path) {
    if (!rel_path || rel_path[0] == '\0') return 1;

    const char *base = strrchr(rel_path, '/');
    base = base ? base + 1 : rel_path;

    if (strcmp(base, ".env") == 0 || strncmp(base, ".env.", 5) == 0) return 1;
    if (has_path_component(rel_path, ".git")) return 1;
    if (has_path_component(rel_path, "node_modules")) return 1;

    static const char *const k_forbidden_exts[] = {
        ".db", ".sqlite", ".sqlite3", ".key", ".pem",
        ".c", ".cc", ".cpp", ".h", ".hpp", ".go", ".py", ".js", ".ts", ".rs"
    };
    for (size_t i = 0; i < sizeof(k_forbidden_exts) / sizeof(k_forbidden_exts[0]); i++) {
        if (ends_with_ci(base, k_forbidden_exts[i])) {
            return 1;
        }
    }
    return 0;
}

static int is_in_assets(const ar_app_manifest_t *m, const char *rel_path) {
    for (int i = 0; i < m->asset_count; i++) {
        if (strcmp(m->assets[i], rel_path) == 0) {
            return 1;
        }
    }
    return 0;
}

int alrios_arapp_validate_allowlist(
    const ar_app_manifest_t *m,
    const char *const *payload_files,
    size_t file_count,
    char *err_buf,
    size_t err_size
) {
    if (!m || (!payload_files && file_count > 0)) {
        set_err(err_buf, err_size, "invalid arguments to allowlist gate");
        return -1;
    }
    if (m->spec_version < 3) {
        return 0;
    }

    for (size_t i = 0; i < file_count; i++) {
        const char *f = payload_files[i];
        if (!is_safe_rel_path(f)) {
            set_err(err_buf, err_size, "unsafe relative path in payload");
            return -1;
        }
        if (alrios_arapp_is_forbidden_artifact(f)) {
            if (err_buf && err_size > 0) {
                snprintf(err_buf, err_size, "forbidden artifact in v3 payload: %s", f);
            }
            return -1;
        }
        int is_entry = (m->entry[0] && strcmp(m->entry, f) == 0) ||
                       (m->bin[0] && strcmp(m->bin, f) == 0);
        if (!is_entry && !is_in_assets(m, f)) {
            if (err_buf && err_size > 0) {
                snprintf(err_buf, err_size, "file not in assets[] allowlist: %s", f);
            }
            return -1;
        }
    }
    return 0;
}

static int check_regular_file_nofollow(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    int ok = (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) ? 0 : -1;
    close(fd);
    return ok;
}

static int is_valid_app_name(const char *name) {
    if (!name || name[0] == '\0' || name[0] == '.') return 0;
    size_t len = strlen(name);
    if (len >= AR_APP_NAME_MAX) return 0;
    if (strstr(name, "..") != NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) {
            return 0;
        }
    }
    return 1;
}

static int open_rel_nofollow_regular(int base_dirfd, const char *rel_path) {
    if (base_dirfd < 0 || !is_safe_rel_path(rel_path)) return -1;
    char copy[1024];
    size_t len = strlen(rel_path);
    if (len >= sizeof(copy)) return -1;
    memcpy(copy, rel_path, len + 1);

    int cur_fd = fcntl(base_dirfd, F_DUPFD_CLOEXEC, 0);
    if (cur_fd < 0) return -1;

    char *cursor = copy;
    while (cursor && *cursor != '\0') {
        char *slash = strchr(cursor, '/');
        if (slash) {
            *slash = '\0';
            int next_fd = openat(cur_fd, cursor, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            close(cur_fd);
            if (next_fd < 0) return -1;
            cur_fd = next_fd;
            cursor = slash + 1;
        } else {
            int leaf_fd = openat(cur_fd, cursor, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            close(cur_fd);
            if (leaf_fd < 0) return -1;
            struct stat st;
            if (fstat(leaf_fd, &st) != 0 || !S_ISREG(st.st_mode)) {
                close(leaf_fd);
                return -1;
            }
            return leaf_fd;
        }
    }
    close(cur_fd);
    return -1;
}

int alrios_arapp_validate_layout(
    const char *project_dir,
    const char *app_name,
    int spec_version,
    char *err_buf,
    size_t err_size
) {
    if (!project_dir || !is_valid_app_name(app_name)) {
        set_err(err_buf, err_size, "invalid project_dir or app_name");
        return -1;
    }
    if (spec_version < 3) {
        return 0;
    }

    char manifest_path[1024];
    char make_path[1024];
    int n1 = snprintf(manifest_path, sizeof(manifest_path), "%s/%s.arappmanifest", project_dir, app_name);
    int n2 = snprintf(make_path, sizeof(make_path), "%s/%s.arappmake", project_dir, app_name);
    if (n1 < 0 || (size_t)n1 >= sizeof(manifest_path) ||
        n2 < 0 || (size_t)n2 >= sizeof(make_path)) {
        set_err(err_buf, err_size, "project path too long");
        return -1;
    }

    if (check_regular_file_nofollow(manifest_path) != 0) {
        set_err(err_buf, err_size, "missing required <app>.arappmanifest for spec_version >= 3");
        return -1;
    }
    if (check_regular_file_nofollow(make_path) != 0) {
        set_err(err_buf, err_size, "missing required <app>.arappmake for spec_version >= 3");
        return -1;
    }
    return 0;
}

static int hex_to_bytes32(const char *hex, uint8_t out[32]) {
    for (size_t i = 0; i < 32; i++) {
        unsigned int hi, lo;
        char c1 = hex[i * 2];
        char c2 = hex[i * 2 + 1];
        if (!isxdigit((unsigned char)c1) || !isxdigit((unsigned char)c2)) return -1;
        hi = (unsigned int)(isdigit((unsigned char)c1) ? c1 - '0' : tolower((unsigned char)c1) - 'a' + 10);
        lo = (unsigned int)(isdigit((unsigned char)c2) ? c2 - '0' : tolower((unsigned char)c2) - 'a' + 10);
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static int sha256_file_fd(int fd, uint8_t out_hash[32]) {
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (!md) return -1;
    if (EVP_DigestInit_ex(md, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(md);
        return -1;
    }

    uint8_t buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        if (EVP_DigestUpdate(md, buf, (size_t)n) != 1) {
            EVP_MD_CTX_free(md);
            return -1;
        }
    }
    if (n < 0) {
        EVP_MD_CTX_free(md);
        return -1;
    }

    unsigned int hlen = 0;
    int ok = EVP_DigestFinal_ex(md, out_hash, &hlen);
    EVP_MD_CTX_free(md);
    return (ok == 1 && hlen == 32) ? 0 : -1;
}

int alrios_arlock_verify_file(
    const char *arlock_path,
    const char *base_dir,
    char *err_buf,
    size_t err_size
) {
    if (!arlock_path || !base_dir) {
        set_err(err_buf, err_size, "invalid arlock arguments");
        return -1;
    }

    int lock_fd = open(arlock_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (lock_fd < 0) {
        set_err(err_buf, err_size, "cannot open .arlock file");
        return -1;
    }
    struct stat lock_st;
    if (fstat(lock_fd, &lock_st) != 0 || !S_ISREG(lock_st.st_mode)) {
        close(lock_fd);
        set_err(err_buf, err_size, ".arlock is not a regular file");
        return -1;
    }
    int base_dirfd = open(base_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (base_dirfd < 0) {
        close(lock_fd);
        set_err(err_buf, err_size, "cannot open base_dir");
        return -1;
    }
    FILE *f = fdopen(lock_fd, "r");
    if (!f) {
        close(base_dirfd);
        close(lock_fd);
        set_err(err_buf, err_size, "fdopen failed on .arlock");
        return -1;
    }

    char line[1024];
    int entries_checked = 0;
    while (fgets(line, sizeof(line), f) != NULL) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0 || line[0] == '#') continue;

        const char *hex = line;
        if (strncmp(hex, "sha256:", 7) == 0) {
            hex += 7;
        }
        if (strlen(hex) < 66) {
            close(base_dirfd);
            fclose(f);
            set_err(err_buf, err_size, "malformed .arlock entry");
            return -1;
        }

        uint8_t expected[32];
        if (hex_to_bytes32(hex, expected) != 0) {
            close(base_dirfd);
            fclose(f);
            set_err(err_buf, err_size, "invalid sha256 hex in .arlock");
            return -1;
        }

        const char *rel = hex + 64;
        while (*rel == ' ' || *rel == '\t') rel++;
        if (!is_safe_rel_path(rel)) {
            close(base_dirfd);
            fclose(f);
            set_err(err_buf, err_size, "unsafe dependency path in .arlock");
            return -1;
        }

        int dep_fd = open_rel_nofollow_regular(base_dirfd, rel);
        if (dep_fd < 0) {
            close(base_dirfd);
            fclose(f);
            set_err(err_buf, err_size, "missing or invalid locked dependency");
            return -1;
        }
        uint8_t actual[32];
        int hrc = sha256_file_fd(dep_fd, actual);
        close(dep_fd);
        if (hrc != 0 || CRYPTO_memcmp(expected, actual, 32) != 0) {
            close(base_dirfd);
            fclose(f);
            set_err(err_buf, err_size, "arlock sha256 mismatch");
            return -1;
        }
        entries_checked++;
    }

    close(base_dirfd);
    fclose(f);
    if (entries_checked == 0) {
        set_err(err_buf, err_size, "empty .arlock file");
        return -1;
    }
    return 0;
}
