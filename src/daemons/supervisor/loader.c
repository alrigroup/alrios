/*
 * Copyright (c) 2027 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#include "alrios/supervisor/loader.h"
#include "alrios/supervisor/context.h"
#include "arapp_parser.h"
#include "ar_path.h"
#include <alrios/platform/aros_hal.h>
#include <alrios/platform/ar_kernel.h>
#include "alrios/sandbox_defs.h"
#include "alrios/sandbox/mounts.h"
#ifdef __linux__
#include "alrios/sandbox/egress_firewall.h"
#endif
#include "alrios/package/arpkg.h"
#include "alrios/package/arapp_v2.h"
#ifdef ALRIOS_HAS_RUST_SEC
#include "alrios_sec.h"
#endif
#include "zip.h"
#include "log.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <errno.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <fcntl.h>
#include <errno.h>

#ifndef R_OK
#define R_OK 4
#endif
#ifndef W_OK
#define W_OK 2
#endif

#define RST "\033[0m"
#define RED "\033[31m"
#define GRN "\033[32m"
#define YLW "\033[33m"
#define CYN "\033[36m"
#define BLD "\033[1m"
#define DIM "\033[2m"

#ifdef _WIN32
    #include <windows.h>
    #include <direct.h>
    #include <process.h>
#else
    #include <dlfcn.h>
    #include <dirent.h>
    #include <unistd.h>
    #include <sys/stat.h>
    #include <sys/prctl.h>
    #include <sys/socket.h>
    #include <netinet/in.h>
    #include <signal.h>
#endif

static void rm_rf(const char *path) {
#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);
    WIN32_FIND_DATAA ffd;
    HANDLE hFind = FindFirstFileA(pattern, &ffd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(ffd.cFileName, ".") == 0 || strcmp(ffd.cFileName, "..") == 0) continue;
            char full[1024];
            snprintf(full, sizeof(full), "%s\\%s", path, ffd.cFileName);
            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                rm_rf(full);
            else
                DeleteFileA(full);
        } while (FindNextFileA(hFind, &ffd) != 0);
        FindClose(hFind);
    }
    RemoveDirectoryA(path);
#else
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", path, entry->d_name);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode))
            rm_rf(full);
        else
            unlink(full);
    }
    closedir(d);
    rmdir(path);
#endif
}

static int is_cache_fresh(const ar_supervisor_context_t *ctx, const char *arapp_path, const char *cache_dir) {
    if (ctx && ctx->force_extract) return 0;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA arapp_info, cache_info;
    if (!GetFileAttributesExA(arapp_path, GetFileExInfoStandard, &arapp_info)) return 0;
    if (!GetFileAttributesExA(cache_dir, GetFileExInfoStandard, &cache_info)) return 0;
    if (!(cache_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    ULARGE_INTEGER arapp_time, cache_time;
    arapp_time.LowPart = arapp_info.ftLastWriteTime.dwLowDateTime;
    arapp_time.HighPart = arapp_info.ftLastWriteTime.dwHighDateTime;
    cache_time.LowPart = cache_info.ftLastWriteTime.dwLowDateTime;
    cache_time.HighPart = cache_info.ftLastWriteTime.dwHighDateTime;
    return cache_time.QuadPart > arapp_time.QuadPart;
#else
    struct stat arapp_stat, cache_stat;
    if (stat(arapp_path, &arapp_stat) != 0) return 0;
    if (stat(cache_dir, &cache_stat) != 0) return 0;
    if (!S_ISDIR(cache_stat.st_mode)) return 0;
    return cache_stat.st_mtime > arapp_stat.st_mtime;
#endif
}

static int read_file(const char *path, char *buf, int max) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int len = (int)fread(buf, 1, (size_t)(max - 1), f);
    fclose(f);
    buf[len] = '\0';
    return len;
}

static int has_arapp_header(const char *path) {
    if (!path) return 0;
    if (zip_is_arapp(path) || zip_is_armake(path)) return 1;
    const char *ext = strrchr(path, '.');
    if (ext && (strcmp(ext, ".arapp") == 0 || strcmp(ext, ".ARAPP") == 0)) return 1;
    return 0;
}

#define ALRIOS_ENTRYPOINT_MAX_SIZE (512ULL * 1024ULL * 1024ULL)
#define ALRIOS_ARAPP_V2_MAX_PKG_SIZE (64ULL * 1024ULL * 1024ULL)

static const char *strip_dot_slash(const char *p) {
    while (p && p[0] == '.' && (p[1] == '/' || p[1] == '\\')) {
        p += 2;
    }
    return p;
}

static int is_safe_entry_relpath(const char *path) {
    const char *p;
    if (!path || path[0] == '\0') return 0;
    if (path[0] == '/' || path[0] == '\\') return 0;
    if (path[1] == ':' && ((path[0] >= 'a' && path[0] <= 'z') ||
                           (path[0] >= 'A' && path[0] <= 'Z'))) {
        return 0;
    }
    p = path;
    while (*p) {
        const char *seg_start;
        size_t seg_len;
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        seg_start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        seg_len = (size_t)(p - seg_start);
        if (seg_len == 2U && seg_start[0] == '.' && seg_start[1] == '.') {
            return 0;
        }
    }
    return 1;
}

static int sha256_regular_file_fd(const char *path, uint8_t out_hash[32]) {
#ifdef _WIN32
    (void)path; (void)out_hash;
    return -1;
#else
    int fd;
    struct stat st;
    EVP_MD_CTX *mdctx;
    uint8_t buf[16384];
    unsigned int digest_len = 0;

    if (!path || !out_hash) return -1;
    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;

    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > ALRIOS_ENTRYPOINT_MAX_SIZE) {
        close(fd);
        return -1;
    }

    mdctx = EVP_MD_CTX_new();
    if (!mdctx) {
        close(fd);
        return -1;
    }
    if (EVP_DigestInit_ex(mdctx, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(mdctx);
        close(fd);
        return -1;
    }

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            if (EVP_DigestUpdate(mdctx, buf, (size_t)n) != 1) {
                EVP_MD_CTX_free(mdctx);
                close(fd);
                return -1;
            }
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            EVP_MD_CTX_free(mdctx);
            close(fd);
            return -1;
        }
    }

    if (EVP_DigestFinal_ex(mdctx, out_hash, &digest_len) != 1 || digest_len != 32U) {
        EVP_MD_CTX_free(mdctx);
        close(fd);
        return -1;
    }
    EVP_MD_CTX_free(mdctx);
    close(fd);
    return 0;
#endif
}

static int zip_evp_digest_cb(const void *data, size_t len, void *ctx) {
    EVP_MD_CTX *mdctx = (EVP_MD_CTX *)ctx;
    if (!mdctx || (!data && len > 0U)) return -1;
    if (len == 0U) return 0;
    return EVP_DigestUpdate(mdctx, data, len) == 1 ? 0 : -1;
}

static int sha256_arapp_v2_entry(const char *package_path, uint8_t out_hash[32], int *out_is_v2) {
#ifdef _WIN32
    (void)package_path; (void)out_hash;
    if (out_is_v2) *out_is_v2 = 0;
    return -1;
#else
    static const uint8_t v2_magic[ALRIOS_ARAPP_V2_MAGIC_SIZE] = {
        'A', 'L', 'R', 'I', 'G', 'R', 'O', 'U',
        'P', '@', 'A', 'R', 'A', 'P', 'P', 0U
    };
    int fd;
    struct stat st;
    uint8_t hdr[ALRIOS_ARAPP_V2_MAGIC_SIZE];
    ssize_t n;
    size_t pkg_len;
    size_t total = 0;
    uint8_t *pkg_buf;
    alrios_arapp_v2_view_t view;
    unsigned int digest_len = 0;

    if (out_is_v2) *out_is_v2 = 0;
    fd = open(package_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return -1;
    }
    if ((size_t)st.st_size < ALRIOS_ARAPP_V2_MAGIC_SIZE) {
        close(fd);
        return -1;
    }
    n = read(fd, hdr, sizeof(hdr));
    if (n != (ssize_t)sizeof(hdr)) {
        close(fd);
        return -1;
    }
    if (memcmp(hdr, v2_magic, sizeof(v2_magic)) != 0) {
        close(fd);
        return -1;
    }
    if (out_is_v2) *out_is_v2 = 1;

    if ((uint64_t)st.st_size > ALRIOS_ARAPP_V2_MAX_PKG_SIZE ||
        (uint64_t)st.st_size < ALRIOS_ARAPP_V2_HEADER_SIZE) {
        close(fd);
        return -1;
    }
    pkg_len = (size_t)st.st_size;
    pkg_buf = (uint8_t *)malloc(pkg_len);
    if (!pkg_buf) {
        close(fd);
        return -1;
    }
    memcpy(pkg_buf, hdr, sizeof(hdr));
    total = sizeof(hdr);
    while (total < pkg_len) {
        ssize_t r = read(fd, pkg_buf + total, pkg_len - total);
        if (r > 0) {
            total += (size_t)r;
        } else if (r == 0) {
            free(pkg_buf);
            close(fd);
            return -1;
        } else if (errno != EINTR) {
            free(pkg_buf);
            close(fd);
            return -1;
        }
    }
    close(fd);

    if (alrios_arapp_v2_validate(pkg_buf, pkg_len, (uint64_t)time(NULL),
                                 ALRIOS_ARAPP_V2_MAX_CLOCK_SKEW_SECONDS, &view) != ALRIOS_ARAPP_V2_OK) {
        free(pkg_buf);
        return -1;
    }
    if ((view.flags & ALRIOS_ARAPP_V2_FLAG_ENCRYPTED_GCM) != 0U) {
        free(pkg_buf);
        return -1;
    }
    if (EVP_Digest(view.ciphertext, view.ciphertext_len,
                   out_hash, &digest_len, EVP_sha256(), NULL) != 1 ||
        digest_len != 32U) {
        free(pkg_buf);
        return -1;
    }
    free(pkg_buf);
    return 0;
#endif
}

static int sha256_package_entry(const char *package_path, const char *entry, uint8_t out_hash[32]) {
    int is_v2 = 0;

    if (!package_path || !entry || !out_hash) return -1;

    if (arpkg_is_arpkg(package_path)) {
        const char *pass = getenv("ALRIOS_PACKAGE_KEY");
        return arpkg_read_entry_sha256(package_path, entry, pass, out_hash) == ARPKG_OK ? 0 : -1;
    }

    if (sha256_arapp_v2_entry(package_path, out_hash, &is_v2) == 0) {
        return 0;
    }
    if (is_v2) {
        return -1;
    }

    zip_reader_t *z = zip_reader_open_arapp(package_path);
    if (!z) z = zip_reader_open(package_path);
    if (!z) return -1;

    const char *norm_target = strip_dot_slash(entry);
    int count = zip_reader_count(z);
    int found_idx = -1;
    for (int i = 0; i < count; i++) {
        zip_entry_t ze;
        if (zip_reader_entry(z, i, &ze) == 0) {
            if (strcmp(strip_dot_slash(ze.name), norm_target) == 0) {
                found_idx = i;
                break;
            }
        }
    }
    if (found_idx < 0) {
        zip_reader_close(z);
        return -1;
    }

    EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
    if (!mdctx) {
        zip_reader_close(z);
        return -1;
    }
    if (EVP_DigestInit_ex(mdctx, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(mdctx);
        zip_reader_close(z);
        return -1;
    }
    int rrc = zip_reader_read_entry_cb(z, found_idx, zip_evp_digest_cb, mdctx);
    unsigned int digest_len = 0;
    if (rrc != 0 || EVP_DigestFinal_ex(mdctx, out_hash, &digest_len) != 1 || digest_len != 32U) {
        EVP_MD_CTX_free(mdctx);
        zip_reader_close(z);
        return -1;
    }
    EVP_MD_CTX_free(mdctx);
    zip_reader_close(z);
    return 0;
}

int ar_supervisor_verify_entrypoint_sha256(const char *app_dir,
                                           const char *entry,
                                           const char *package_path) {
    char entry_path[1024];
    int written;
    uint8_t disk_sha256[32];
    uint8_t pkg_sha256[32];

    if (!app_dir || app_dir[0] == '\0' ||
        !entry || entry[0] == '\0' ||
        !package_path || package_path[0] == '\0') {
        return -1;
    }
    if (!is_safe_entry_relpath(entry)) {
        return -1;
    }

#ifdef _WIN32
    written = snprintf(entry_path, sizeof(entry_path), "%s\\%s", app_dir, entry);
#else
    written = snprintf(entry_path, sizeof(entry_path), "%s/%s", app_dir, entry);
#endif
    if (written <= 0 || (size_t)written >= sizeof(entry_path)) {
        return -1;
    }

    if (sha256_regular_file_fd(entry_path, disk_sha256) != 0) {
        return -1;
    }
    if (sha256_package_entry(package_path, entry, pkg_sha256) != 0) {
        return -1;
    }
    if (CRYPTO_memcmp(disk_sha256, pkg_sha256, 32U) != 0) {
        return -1;
    }
    return 0;
}

static void extract_arapp(const char *archive, const char *outdir) {
    rm_rf(outdir);
    if (arpkg_is_arpkg(archive)) {
        const char *pass = getenv("ALRIOS_PACKAGE_KEY");
        int rc = arpkg_unpack(archive, outdir, pass);
        if (rc == 0) {
            alri_printf("    " GRN "✓" RST " Unpacked proprietary ARPKG package: " DIM "%s" RST "\n", archive);
            return;
        } else if (rc == -2) {
            alri_printf("    " RED "x" RST " Encrypted ARPKG requires license key / passphrase: " DIM "%s" RST "\n", archive);
            return;
        } else if (rc == -3) {
            alri_printf("    " RED "x" RST " ARPKG decryption authentication failed: " DIM "%s" RST "\n", archive);
            return;
        }
        alri_printf("    " RED "x" RST " Failed to unpack ARPKG package (rc=%d): " DIM "%s" RST "\n", rc, archive);
        return;
    }
    zip_reader_t *z = zip_reader_open_arapp(archive);
    if (!z) z = zip_reader_open(archive);
    if (!z) {
        alri_printf("    " RED "x" RST " Failed to open: " DIM "%s" RST "\n", archive);
        return;
    }

    int count = zip_reader_count(z);
    alri_printf("    " DIM "→ extracting" RST " %s  (" DIM "%d entries" RST ")\n", archive, count);
    for (int i = 0; i < count; i++) {
        if (zip_reader_extract(z, i, outdir) == 0) {
            zip_entry_t e;
            zip_reader_entry(z, i, &e);
            alri_printf("    " DIM "  %s" RST "\n", e.name);
        }
    }
    zip_reader_close(z);
}

static int is_exe_file(const char *path) {
    if (!path) return 0;
    const char *ext = strrchr(path, '.');
    if (ext) {
        if (strcmp(ext, ".exe") == 0 || strcmp(ext, ".EXE") == 0) return 1;
        if (strcmp(ext, ".arlib") == 0 || strcmp(ext, ".so") == 0 || strcmp(ext, ".dll") == 0 || strcmp(ext, ".dylib") == 0) return 0;
    }
#ifndef _WIN32
    return 1;
#else
    return 0;
#endif
}

static void register_runtime(const ar_app_manifest_t *m, const char *extracted_dir) {
    char entry[AR_ENTRY_MAX] = {0};
    char platform[32];
    ar_platform_detect(platform, sizeof(platform));

    if (ar_manifest_get_platform_entry(m, platform, entry, sizeof(entry)) != 0)
        snprintf(entry, sizeof(entry), "%s", m->entry);

    if (!entry[0]) return;

    char full_path[1024];
    snprintf(full_path, sizeof(full_path), "%s%c%s", extracted_dir,
#ifdef _WIN32
             '\\',
#else
             '/',
#endif
             entry);

    ar_path_register(m->name, full_path);
    alri_printf("    " GRN "✓" RST " Runtime " CYN "%s" RST " v" DIM "%s" RST " registered at " DIM "%s" RST "\n",
           m->name, m->version, full_path);
}

static int file_exists(const char *path) {
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
#else
    struct stat st;
    return (stat(path, &st) == 0 && !S_ISDIR(st.st_mode));
#endif
}

#ifdef _WIN32
#define PATH_SEP '\\'
#else
#define PATH_SEP '/'
#endif

static void ar_log_format_timestamp(char *buf, size_t size) {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    if (t) {
        strftime(buf, size, "%Y-%m-%d %H:%M:%S", t);
    } else {
        snprintf(buf, size, "2026-01-01 00:00:00");
    }
}

static void ar_ensure_app_log_files(ar_supervisor_context_t *ctx, const char *app_name,
                                    int *out_stdout_fd, int *out_stderr_fd) {
    *out_stdout_fd = -1;
    *out_stderr_fd = -1;
    if (!ctx || !app_name || app_name[0] == '\0') return;

    char dir[1024];
    snprintf(dir, sizeof(dir), "%s%clogs", ctx->base_dir, PATH_SEP);
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    snprintf(dir, sizeof(dir), "%s%clogs%capps", ctx->base_dir, PATH_SEP, PATH_SEP);
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    snprintf(dir, sizeof(dir), "%s%clogs%capps%c%s", ctx->base_dir, PATH_SEP, PATH_SEP, PATH_SEP, app_name);
#ifdef _WIN32
    _mkdir(dir);
#else
    mkdir(dir, 0755);
#endif

    char out_file[1024];
    snprintf(out_file, sizeof(out_file), "%s%cstdout.log", dir, PATH_SEP);
#ifndef _WIN32
    struct stat st_out;
    if (stat(out_file, &st_out) == 0 && st_out.st_size > 10 * 1024 * 1024) {
        char old_out[1050];
        snprintf(old_out, sizeof(old_out), "%s.1", out_file);
        unlink(old_out);
        rename(out_file, old_out);
    }
    *out_stdout_fd = open(out_file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
#else
    *out_stdout_fd = _open(out_file, _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY, 0640);
#endif

    char err_file[1024];
    snprintf(err_file, sizeof(err_file), "%s%cstderr.log", dir, PATH_SEP);
#ifndef _WIN32
    struct stat st_err;
    if (stat(err_file, &st_err) == 0 && st_err.st_size > 10 * 1024 * 1024) {
        char old_err[1050];
        snprintf(old_err, sizeof(old_err), "%s.1", err_file);
        unlink(old_err);
        rename(err_file, old_err);
    }
    *out_stderr_fd = open(err_file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
#else
    *out_stderr_fd = _open(err_file, _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY, 0640);
#endif

    char life_file[1024];
    snprintf(life_file, sizeof(life_file), "%s%clifecycle.log", dir, PATH_SEP);
    FILE *f = fopen(life_file, "a");
    if (f) {
        char ts[64];
        ar_log_format_timestamp(ts, sizeof(ts));
        fprintf(f, "[%s] [LIFECYCLE] App '%s' spawning process\n", ts, app_name);
        fclose(f);
    }
}

static void ar_log_app_event(ar_supervisor_context_t *ctx, const char *app_name, int pid, const char *event) {
    if (!ctx || !app_name || app_name[0] == '\0') return;
    char life_file[1024];
    snprintf(life_file, sizeof(life_file), "%s%clogs%capps%c%s%clifecycle.log",
             ctx->base_dir, PATH_SEP, PATH_SEP, PATH_SEP, app_name, PATH_SEP);
    FILE *f = fopen(life_file, "a");
    if (f) {
        char ts[64];
        ar_log_format_timestamp(ts, sizeof(ts));
        fprintf(f, "[%s] [LIFECYCLE] App '%s' (PID %d): %s\n", ts, app_name, pid, event);
        fclose(f);
    }
}

static void json_escape(const char *in, char *out, size_t out_size) {
    size_t used = 0;
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!in) return;
    for (const unsigned char *p = (const unsigned char *)in; *p; ++p) {
        const char *esc = NULL;
        char tmp[8];
        switch (*p) {
            case '"': esc = "\\\""; break;
            case '\\': esc = "\\\\"; break;
            case '\n': esc = "\\n"; break;
            case '\r': esc = "\\r"; break;
            case '\t': esc = "\\t"; break;
            default:
                if (*p < 0x20) {
                    snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned)*p);
                    esc = tmp;
                }
                break;
        }
        if (esc) {
            size_t len = strlen(esc);
            if (used + len + 1 >= out_size) break;
            memcpy(out + used, esc, len);
            used += len;
        } else {
            if (used + 2 >= out_size) break;
            out[used++] = (char)*p;
        }
    }
    out[used] = '\0';
}

/* Persist a failed start even when the process never exists. This is the
 * operator-facing source of truth for `alrios start` / `alrios doctor`. */
static void app_record_failure(ar_supervisor_context_t *ctx, loader_app_t *a,
                               const char *stage, int error_code, const char *detail) {
    if (!a) return;

    snprintf(a->last_start_stage, sizeof(a->last_start_stage), "%s",
             stage && stage[0] ? stage : "UNKNOWN");
    a->last_start_errno = error_code;
    snprintf(a->last_error, sizeof(a->last_error), "%s",
             detail && detail[0] ? detail : "unknown failure");
    a->pid = 0;
    a->state = APP_CRASHED;

    if (ctx) {
        int out_fd = -1, err_fd = -1;
        ar_ensure_app_log_files(ctx, a->name, &out_fd, &err_fd);
        if (out_fd >= 0) close(out_fd);
        if (err_fd >= 0) close(err_fd);

        char dir[1024];
        snprintf(dir, sizeof(dir), "%s%clogs%capps%c%s", ctx->base_dir, PATH_SEP,
                 PATH_SEP, PATH_SEP, a->name);
        char json_path[1100];
        snprintf(json_path, sizeof(json_path), "%s%cfailure.json", dir, PATH_SEP);

        char esc_detail[1024];
        char esc_error[256];
        char ts[64] = {0};
        json_escape(a->last_error, esc_detail, sizeof(esc_detail));
        json_escape(strerror(error_code > 0 ? error_code : 0), esc_error, sizeof(esc_error));
        ar_log_format_timestamp(ts, sizeof(ts));

        FILE *f = fopen(json_path, "w");
        if (f) {
            fprintf(f,
                    "{\n"
                    "  \"app\": \"%s\",\n"
                    "  \"stage\": \"%s\",\n"
                    "  \"errno\": %d,\n"
                    "  \"error\": \"%s\",\n"
                    "  \"detail\": \"%s\",\n"
                    "  \"timestamp\": \"%s\"\n"
                    "}\n",
                    a->name, a->last_start_stage, a->last_start_errno,
                    esc_error, esc_detail, ts);
            fclose(f);
        }

        char lifecycle[768];
        snprintf(lifecycle, sizeof(lifecycle),
                 "Start failed: stage=%s errno=%d (%s) detail=%s",
                 a->last_start_stage, a->last_start_errno,
                 strerror(error_code > 0 ? error_code : 0), a->last_error);
        ar_log_app_event(ctx, a->name, 0, lifecycle);
    }

    alri_printf("    " RED "x" RST " " BLD "%s" RST " start failed: stage=" CYN "%s" RST
                " errno=%d (%s) — %s\n",
                a->name, a->last_start_stage, a->last_start_errno,
                strerror(error_code > 0 ? error_code : 0), a->last_error);
}

static void close_app_pipes(loader_app_t *a) {
    if (!a) return;
#ifdef _WIN32
    if (a->stdout_pipe_fd >= 0) { _close(a->stdout_pipe_fd); a->stdout_pipe_fd = -1; }
    if (a->stderr_pipe_fd >= 0) { _close(a->stderr_pipe_fd); a->stderr_pipe_fd = -1; }
    if (a->stdout_log_fd >= 0) { _close(a->stdout_log_fd); a->stdout_log_fd = -1; }
    if (a->stderr_log_fd >= 0) { _close(a->stderr_log_fd); a->stderr_log_fd = -1; }
#else
    if (a->stdout_pipe_fd >= 0) { close(a->stdout_pipe_fd); a->stdout_pipe_fd = -1; }
    if (a->stderr_pipe_fd >= 0) { close(a->stderr_pipe_fd); a->stderr_pipe_fd = -1; }
    if (a->stdout_log_fd >= 0) { close(a->stdout_log_fd); a->stdout_log_fd = -1; }
    if (a->stderr_log_fd >= 0) { close(a->stderr_log_fd); a->stderr_log_fd = -1; }
#endif
}

static void drain_app_pipes(loader_app_t *a) {
    if (!a) return;
    if (a->stdout_pipe_fd >= 0) {
        if (ar_ringbuf_drain_fd(&a->ringbuf, a->stdout_pipe_fd, a->stdout_log_fd) == 0) {
#ifdef _WIN32
            _close(a->stdout_pipe_fd);
#else
            close(a->stdout_pipe_fd);
#endif
            a->stdout_pipe_fd = -1;
        }
    }
    if (a->stderr_pipe_fd >= 0) {
        if (ar_ringbuf_drain_fd(&a->ringbuf, a->stderr_pipe_fd, a->stderr_log_fd) == 0) {
#ifdef _WIN32
            _close(a->stderr_pipe_fd);
#else
            close(a->stderr_pipe_fd);
#endif
            a->stderr_pipe_fd = -1;
        }
    }
}

static int open_nonblock_pipe(int pipe_fds[2]) {
#ifdef _WIN32
    (void)pipe_fds;
    return -1;
#else
    if (pipe2(pipe_fds, O_CLOEXEC) != 0) return -1;
    int fl = fcntl(pipe_fds[0], F_GETFL, 0);
    if (fl < 0 || fcntl(pipe_fds[0], F_SETFL, fl | O_NONBLOCK) != 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }
    return 0;
#endif
}

static void handle_app_termination(ar_supervisor_context_t *ctx, loader_app_t *a, int code) {
    if (!a) return;
    drain_app_pipes(a);
    close_app_pipes(a);
    if (a->secrets_dir[0] != '\0') {
        ar_supervisor_cleanup_app_secrets_dir(a->secrets_dir);
        a->secrets_dir[0] = '\0';
    }
    int dead_pid = a->pid;
    a->pid = 0;

    if (code == 0) {
        a->last_exit_code = 0;
        a->last_signal = 0;
        a->state = APP_STOPPED;
        return;
    }

    int exit_code = (code > 0) ? code : 0;
    int term_signal = (code < 0) ? -code : 0;
    a->last_exit_code = exit_code;
    a->last_signal = term_signal;
    a->state = APP_CRASHED;

    char crash_dir[1024];
    if (ar_crash_resolve_log_dir(ctx ? ctx->crash_log_dir : NULL,
                                 ctx ? ctx->base_dir : NULL,
                                 crash_dir, sizeof(crash_dir)) == 0) {
        (void)ar_crash_write_log(crash_dir, a->name, dead_pid,
                                 exit_code, term_signal, &a->ringbuf);
    }

    uint64_t now_ms = ar_time_ms();
    (void)ar_watchdog_record_crash(&a->watchdog,
                                   ctx ? &ctx->watchdog_cfg : NULL,
                                   now_ms);
}

#ifdef __linux__
static int spawn_isolated_app_process(ar_supervisor_context_t *ctx,
                                      const ar_app_manifest_t *m,
                                      const char *app_dir,
                                      const char *exec_path,
                                      const char *runtime_path,
                                      const char *secrets_dir,
                                      char *const argv[],
                                      char *const envp[],
                                      unsigned int flags,
                                      int stdout_fd,
                                      int stderr_fd) {
    uint32_t uid = 0U;
    uint32_t gid = 0U;
    if (!m || alrios_sandbox_derive_app_id_ugid(m->name, &uid, &gid) != 0) {
        return -1;
    }

    char data_dir[1024];
    data_dir[0] = '\0';
    if (access("/var/lib/alrios/data", F_OK) == 0) {
        int n = snprintf(data_dir, sizeof(data_dir), "/var/lib/alrios/data/%s", m->name);
        if (n < 0 || (size_t)n >= sizeof(data_dir)) {
            return -1;
        }
    } else if (ctx && ctx->base_dir[0] != '\0') {
        char data_base[1024];
        int n = snprintf(data_base, sizeof(data_base), "%s/data", ctx->base_dir);
        if (n > 0 && (size_t)n < sizeof(data_base)) {
            (void)mkdir(data_base, 0755);
            n = snprintf(data_dir, sizeof(data_dir), "%s/%s", data_base, m->name);
            if (n < 0 || (size_t)n >= sizeof(data_dir)) {
                return -1;
            }
        }
    }

    if (data_dir[0] != '\0') {
        if (mkdir(data_dir, 0700) != 0 && errno != EEXIST) {
            data_dir[0] = '\0';
        } else if (geteuid() == 0) {
            int dir_fd = open(data_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (dir_fd < 0) {
                return -1;
            }
            if (fchown(dir_fd, (uid_t)uid, (gid_t)gid) != 0) {
                (void)close(dir_fd);
                return -1;
            }
            (void)close(dir_fd);
        }
    }

    const char *rx_roots[32];
    size_t rx_count = 0U;
    if (app_dir && app_dir[0] != '\0' && access(app_dir, F_OK) == 0) {
        rx_roots[rx_count++] = app_dir;
    }
    if (runtime_path && runtime_path[0] != '\0' && access(runtime_path, F_OK) == 0) {
        rx_roots[rx_count++] = runtime_path;
    }
    if (secrets_dir && secrets_dir[0] != '\0' && access(secrets_dir, F_OK) == 0) {
        rx_roots[rx_count++] = secrets_dir;
    }

    /* Runtime basics (node/python/etc.) plus the files the C library reads
     * during startup and name resolution. Keep this list read-only and
     * narrow: no whole /proc, no /sys. */
    static const char *const sys_rx_candidates[] = {
        "/lib", "/lib64", "/usr/lib", "/usr/lib64",
        "/etc/ld.so.cache", "/dev/null", "/dev/urandom",
        "/etc/ssl", "/etc/resolv.conf", "/etc/hosts", "/etc/nsswitch.conf",
        "/etc/passwd", "/etc/group", "/etc/localtime",
        "/proc/self", "/proc/cpuinfo", "/proc/meminfo",
        "/sys/devices/system/cpu"
    };
    for (size_t i = 0U; i < sizeof(sys_rx_candidates) / sizeof(sys_rx_candidates[0]); ++i) {
        if (rx_count < (sizeof(rx_roots) / sizeof(rx_roots[0])) &&
            access(sys_rx_candidates[i], F_OK) == 0) {
            rx_roots[rx_count++] = sys_rx_candidates[i];
        }
    }

    const char *rw_roots[1];
    size_t rw_count = 0U;
    if (data_dir[0] != '\0' && access(data_dir, F_OK) == 0) {
        rw_roots[rw_count++] = data_dir;
    }

    alrios_profile_t profile = PROFILE_ENTERPRISE_BAL;
    if (ctx) {
        (void)ar_supervisor_policy_get_profile(ctx, &profile);
    }

    ar_process_isolation_opts_t iso;
    memset(&iso, 0, sizeof(iso));
    iso.struct_version = AR_PROCESS_ISOLATION_ABI_VERSION;
    iso.struct_size = (uint32_t)sizeof(iso);
    iso.uid = (unsigned long)uid;
    iso.gid = (unsigned long)gid;
    iso.landlock_rx_roots = rx_roots;
    iso.landlock_rx_count = rx_count;
    iso.landlock_rw_roots = rw_roots;
    iso.landlock_rw_count = rw_count;
    iso.require_landlock = (profile == PROFILE_SOVEREIGN_MAX) ? 1 : 0;
    iso.enable_seccomp = 1;
    iso.drop_privileges_if_root = 1;
    iso.apply_seccomp_fn = alrios_sandbox_apply_seccomp;

    if (geteuid() == 0) {
        const size_t max_net_rules = sizeof(m->net_rules) / sizeof(m->net_rules[0]);
        if (m->net_rule_count < 0 || (size_t)m->net_rule_count > max_net_rules) {
            return -1;
        }
        alrios_egress_policy_t egress_pol;
        if (alrios_egress_policy_init(&egress_pol, uid, 1) != 0) {
            return -1;
        }
        for (size_t ni = 0U; ni < (size_t)m->net_rule_count; ni++) {
            if (m->net_rules[ni].kind == AR_NET_RULE_OUTBOUND) {
                if (alrios_egress_policy_add_rule(
                        &egress_pol,
                        m->net_rules[ni].host,
                        m->net_rules[ni].port,
                        ALRIOS_EGRESS_PROTO_TCP) != 0) {
                    return -1;
                }
            }
        }
        if (alrios_egress_apply_policy(&egress_pol) != 0) {
            return -1;
        }
    }

    return ar_process_spawn_isolated(
        exec_path, argv, envp, app_dir,
        flags | AR_PROCESS_FLAG_NO_DUMPABLE | AR_PROCESS_FLAG_NO_NEW_PRIVS,
        stdout_fd, stderr_fd, &iso);
}
#endif

static void spawn_survive_check(ar_supervisor_context_t *ctx, loader_app_t *a) {
    if (!a || a->state != APP_RUNNING || a->pid <= 0) return;
    for (int i = 0; i < 6; i++) {
        drain_app_pipes(a);
        int code = 0;
        if (ar_process_wait_status(a->pid, &code) != 0) {
            int pid = a->pid;
            char detail[160];
            handle_app_termination(ctx, a, code);
            if (code < 0)
                snprintf(detail, sizeof(detail),
                         "process died right after start (pid %d, signal %d)", pid, -code);
            else
                snprintf(detail, sizeof(detail),
                         "process died right after start (pid %d, exit code %d)", pid, code);
            app_record_failure(ctx, a, "SPAWN", EIO, detail);
            return;
        }
        ar_sleep_ms(50);
    }
}

static void free_simple_envp(char **envp) {
    if (!envp) return;
    for (size_t i = 0; envp[i] != NULL; i++) {
        OPENSSL_cleanse(envp[i], strlen(envp[i]));
        free(envp[i]);
    }
    free(envp);
}

static char **build_secrets_dir_envp(const char *secrets_dir) {
    static const char *const passthrough_vars[] = {
        "PATH", "HOME", "NODE_ENV", "TMPDIR", "LANG", "TZ"
    };
    const size_t pt_count = sizeof(passthrough_vars) / sizeof(passthrough_vars[0]);
    char **envp = (char **)calloc(pt_count + 2U, sizeof(char *));
    if (!envp) return NULL;

    size_t idx = 0U;
    size_t sd_len = strlen("ALRIOS_SECRETS_DIR=") + strlen(secrets_dir) + 1U;
    envp[idx] = (char *)malloc(sd_len);
    if (!envp[idx]) {
        free_simple_envp(envp);
        return NULL;
    }
    snprintf(envp[idx], sd_len, "ALRIOS_SECRETS_DIR=%s", secrets_dir);
    idx++;

    for (size_t i = 0U; i < pt_count; i++) {
        const char *val = getenv(passthrough_vars[i]);
        if (!val || val[0] == '\0') continue;
        size_t len = strlen(passthrough_vars[i]) + 1U + strlen(val) + 1U;
        envp[idx] = (char *)malloc(len);
        if (!envp[idx]) {
            free_simple_envp(envp);
            return NULL;
        }
        snprintf(envp[idx], len, "%s=%s", passthrough_vars[i], val);
        idx++;
    }
    envp[idx] = NULL;
    return envp;
}

static int spawn_with_pipes(ar_supervisor_context_t *ctx,
                            const ar_app_manifest_t *m,
                            const char *app_name,
                            loader_app_t *a,
                            const char *exe_path,
                            const char *runtime_path,
                            char *const argv[],
                            const char *app_dir,
                            unsigned int flags) {
    char **app_envp = NULL;
    char secrets_dir[1024];
    secrets_dir[0] = '\0';

    if (m && m->secret_count > 0) {
        uint32_t target_uid = 0U;
        uint32_t target_gid = 0U;
#ifdef __linux__
        if (alrios_sandbox_derive_app_id_ugid(m->name, &target_uid, &target_gid) != 0) {
            app_record_failure(ctx, a, "SPAWN", EACCES,
                               "failed to derive app uid/gid for vault secrets");
            return -1;
        }
#endif
        if (ar_supervisor_prepare_app_secrets_dir(ctx, m, target_uid, target_gid,
                                                  secrets_dir, sizeof(secrets_dir)) != 0) {
            app_record_failure(ctx, a, "SPAWN", EACCES,
                               "vault secret materialization failed (fail-closed)");
            return -1;
        }
        app_envp = build_secrets_dir_envp(secrets_dir);
        if (!app_envp) {
            ar_supervisor_cleanup_app_secrets_dir(secrets_dir);
            app_record_failure(ctx, a, "SPAWN", ENOMEM,
                               "failed to allocate ALRIOS_SECRETS_DIR envp");
            return -1;
        }
    }

    if (a) {
        close_app_pipes(a);
        ar_ringbuf_reset(&a->ringbuf);
        if (a->secrets_dir[0] != '\0' && strcmp(a->secrets_dir, secrets_dir) != 0) {
            ar_supervisor_cleanup_app_secrets_dir(a->secrets_dir);
            a->secrets_dir[0] = '\0';
        }
    }

    int log_out_fd = -1, log_err_fd = -1;
    ar_ensure_app_log_files(ctx, app_name, &log_out_fd, &log_err_fd);

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    int have_out_pipe = (open_nonblock_pipe(out_pipe) == 0);
    int have_err_pipe = (open_nonblock_pipe(err_pipe) == 0);

    int child_stdout = have_out_pipe ? out_pipe[1] : log_out_fd;
    int child_stderr = have_err_pipe ? err_pipe[1] : log_err_fd;

#ifdef __linux__
    int pid = (m != NULL)
        ? spawn_isolated_app_process(ctx, m, app_dir, exe_path, runtime_path,
                                     secrets_dir[0] ? secrets_dir : NULL,
                                     argv, app_envp, flags, child_stdout, child_stderr)
        : ar_process_spawn_redirect(exe_path, argv, app_envp, app_dir,
                                    flags, child_stdout, child_stderr);
#else
    (void)runtime_path;
    int pid = ar_process_spawn_redirect(exe_path, argv, app_envp, app_dir,
                                        flags, child_stdout, child_stderr);
#endif
    free_simple_envp(app_envp);

    if (pid > 0 && a != NULL && secrets_dir[0] != '\0') {
        snprintf(a->secrets_dir, sizeof(a->secrets_dir), "%s", secrets_dir);
    } else if (pid <= 0 && secrets_dir[0] != '\0') {
        ar_supervisor_cleanup_app_secrets_dir(secrets_dir);
    }

#ifdef _WIN32
    if (have_out_pipe) { _close(out_pipe[1]); out_pipe[1] = -1; }
    if (have_err_pipe) { _close(err_pipe[1]); err_pipe[1] = -1; }
#else
    if (have_out_pipe) { close(out_pipe[1]); out_pipe[1] = -1; }
    if (have_err_pipe) { close(err_pipe[1]); err_pipe[1] = -1; }
#endif

    if (pid > 0 && a != NULL) {
        if (have_out_pipe) {
            a->stdout_pipe_fd = out_pipe[0];
            a->stdout_log_fd = log_out_fd;
        } else {
#ifdef _WIN32
            if (log_out_fd >= 0) _close(log_out_fd);
#else
            if (log_out_fd >= 0) close(log_out_fd);
#endif
        }
        if (have_err_pipe) {
            a->stderr_pipe_fd = err_pipe[0];
            a->stderr_log_fd = log_err_fd;
        } else {
#ifdef _WIN32
            if (log_err_fd >= 0) _close(log_err_fd);
#else
            if (log_err_fd >= 0) close(log_err_fd);
#endif
        }
    } else {
#ifdef _WIN32
        if (have_out_pipe) _close(out_pipe[0]);
        if (have_err_pipe) _close(err_pipe[0]);
        if (log_out_fd >= 0) _close(log_out_fd);
        if (log_err_fd >= 0) _close(log_err_fd);
#else
        if (have_out_pipe) close(out_pipe[0]);
        if (have_err_pipe) close(err_pipe[0]);
        if (log_out_fd >= 0) close(log_out_fd);
        if (log_err_fd >= 0) close(log_err_fd);
#endif
    }

    return pid;
}

static void load_native(ar_supervisor_context_t *ctx, const ar_app_manifest_t *m, const char *app_dir, loader_app_t *a) {
    char entry[AR_ENTRY_MAX] = {0};
    char platform[32];
    ar_platform_detect(platform, sizeof(platform));

    if (ar_manifest_get_platform_entry(m, platform, entry, sizeof(entry)) != 0 || !entry[0])
        snprintf(entry, sizeof(entry), "%s", m->entry);

    char libpath[1024];
#ifdef _WIN32
    snprintf(libpath, sizeof(libpath), "%s\\%s", app_dir, entry);
#else
    snprintf(libpath, sizeof(libpath), "%s/%s", app_dir, entry);
#endif

    if (!file_exists(libpath)) {
        char alt_path[1024];
        if (is_exe_file(libpath)) {
            snprintf(alt_path, sizeof(alt_path), "%s", libpath);
            char *dot = strrchr(alt_path, '.');
            if (dot) *dot = '\0';
            if (file_exists(alt_path)) {
                snprintf(libpath, sizeof(libpath), "%s", alt_path);
            }
        } else {
            snprintf(alt_path, sizeof(alt_path), "%s.exe", libpath);
            if (file_exists(alt_path)) {
                snprintf(libpath, sizeof(libpath), "%s", alt_path);
            }
        }
    }

    if (is_exe_file(libpath)) {
#ifndef _WIN32
        chmod(libpath, 0755);
#endif
        if (!file_exists(libpath)) {
            if (a) { a->pid = 0; a->state = APP_CRASHED; }
            alri_printf("    " RED "x" RST " Binary not found for " BLD "%s" RST ": " DIM "%s" RST "\n",
                        m->name, libpath);
            return;
        }
        char *argv[2];
        argv[0] = libpath;
        argv[1] = NULL;
        int pid = spawn_with_pipes(ctx, m, m->name, a, libpath, NULL, argv, app_dir,
                                   AR_PROCESS_FLAG_CLOSE_EXTRA_FDS |
                                   AR_PROCESS_FLAG_NEW_GROUP);
        if (pid > 0) {
            ar_log_app_event(ctx, m->name, pid, "Process spawned and running");
            void *pg = ctx ? ctx->proc_group : NULL;
            if (pg && ar_process_group_add(pg, pid) != 0) {
                (void)ar_process_signal(pid, AR_PROCESS_SIGNAL_KILL, 1);
                (void)ar_process_signal(pid, AR_PROCESS_SIGNAL_KILL, 0);
                (void)ar_process_wait(pid);
                if (a) { close_app_pipes(a); a->pid = 0; a->state = APP_CRASHED; }
                ar_log_app_event(ctx, m->name, pid, "Failed to track process in group");
                alri_printf("    " RED "x" RST " Failed to track " BLD "%s" RST " process\n", m->name);
                return;
            }
            if (a) { a->pid = pid; a->state = APP_RUNNING; }
            alri_printf("    " GRN "✓" RST " " BLD "%s" RST " started (" DIM "pid %d" RST " " DIM "%s" RST ")\n",
                        m->name, pid, libpath);
            spawn_survive_check(ctx, a);
        } else {
            int child_errno = (pid < 0) ? -pid : EIO;
            char detail[512];
            snprintf(detail, sizeof(detail), "failed to execute native binary %s", libpath);
            app_record_failure(ctx, a, "SPAWN", child_errno, detail);
        }
        return;
    }

    void *handle = ar_module_load(libpath);
    if (!handle) {
        char detail[512];
        snprintf(detail, sizeof(detail), "failed to load native binary %s", libpath);
        app_record_failure(ctx, a, "ENTRY", ENOEXEC, detail);
        return;
    }

    for (int i = 0; i < m->service_count; i++) {
        const ar_service_def_t *svc = &m->services[i];
        int (*service_entry)(void) = NULL;
        *(void **)(&service_entry) = ar_module_sym(handle, svc->entry);
        if (!service_entry) {
            alri_printf("    " YLW "!" RST " Symbol '" DIM "%s" RST "' not found in " BLD "%s" RST "\n", svc->entry, m->entry);
            continue;
        }
        ar_svc_register(svc->name, service_entry);
        alri_printf("    " GRN "✓" RST " Service " CYN "%s" RST " registered\n", svc->name);
    }
}

static void spawn_script(ar_supervisor_context_t *ctx, const ar_app_manifest_t *m, const char *app_dir, loader_app_t *a) {
    char script_path[1024];
#ifdef _WIN32
    snprintf(script_path, sizeof(script_path), "%s\\%s", app_dir, m->entry);
#else
    snprintf(script_path, sizeof(script_path), "%s/%s", app_dir, m->entry);
#endif

    const char *rt_name = "?";
    const char *rt_path = NULL;
    char rt_buf[1024] = {0};
    int extra_args = 0;
    switch (m->runtime) {
        case AR_RUNTIME_PYTHON3: rt_name = "python3"; extra_args = 1; break;
        case AR_RUNTIME_NODE:    rt_name = "node";    break;
        case AR_RUNTIME_JAVA:    rt_name = "java";    break;
        case AR_RUNTIME_LUA:     rt_name = "lua";     break;
        case AR_RUNTIME_RUBY:    rt_name = "ruby";    break;
        case AR_RUNTIME_GO:      rt_name = "go";      break;
        default:
            app_record_failure(ctx, a, "MANIFEST", EINVAL, "unknown runtime in manifest");
            return;
    }

    /* Resolve to an absolute path before isolation: execve() receives a
     * non-NULL envp for apps with secrets, so a bare "node" would be looked
     * up relative to the app directory. Landlock also needs the real binary
     * path in its read/execute roots. */
    if (ar_path_resolve(rt_name, rt_buf, sizeof(rt_buf)) == 0) {
        rt_path = rt_buf;
    }
    if (!rt_path) {
        char detail[256];
        snprintf(detail, sizeof(detail), "runtime \"%s\" not found in PATH", rt_name);
        app_record_failure(ctx, a, "RUNTIME_NOT_FOUND", ENOENT, detail);
        return;
    }

    char *argv[6];
    argv[0] = (char *)rt_path;
    int ai = 1;
    if (m->runtime == AR_RUNTIME_GO) {
        argv[ai++] = "run";
    } else if (extra_args) {
        argv[ai++] = "-u";
    }
    argv[ai++] = script_path;
    argv[ai] = NULL;

    int pid = spawn_with_pipes(ctx, m, m->name, a, rt_path, rt_path, argv, app_dir,
                               AR_PROCESS_FLAG_SEARCH_PATH |
                               AR_PROCESS_FLAG_CLOSE_EXTRA_FDS |
                               AR_PROCESS_FLAG_NEW_GROUP);
    if (pid > 0) {
        ar_log_app_event(ctx, m->name, pid, "Script/Runtime process spawned and running");
        void *pg = ctx ? ctx->proc_group : NULL;
        if (pg && ar_process_group_add(pg, pid) != 0) {
            (void)ar_process_signal(pid, AR_PROCESS_SIGNAL_KILL, 1);
            (void)ar_process_signal(pid, AR_PROCESS_SIGNAL_KILL, 0);
            (void)ar_process_wait(pid);
            if (a) { close_app_pipes(a); a->pid = 0; a->state = APP_CRASHED; }
            app_record_failure(ctx, a, "TRACK", errno ? errno : EIO,
                               "process started but could not be tracked");
            return;
        }
        if (a) { a->pid = pid; a->state = APP_RUNNING; }
        alri_printf("    " GRN "✓" RST " " BLD "%s" RST " started (" DIM "pid %d" RST ")\n", m->name, (int)pid);
        spawn_survive_check(ctx, a);
    } else {
        int child_errno = (pid < 0) ? -pid : EIO;
        char detail[512];
        snprintf(detail, sizeof(detail), "failed to execute %s %s", rt_path, script_path);
        app_record_failure(ctx, a, "SPAWN", child_errno, detail);
    }
}

static int try_read_manifest(const char *path, char *json, int json_size, ar_app_manifest_t *m) {
    int len = read_file(path, json, json_size);
    if (len < 0) return -1;

    char *data = json;
    while (data < json + len && (*data == ' ' || *data == '\t' || *data == '\n' || *data == '\r'))
        data++;
    if (json + len - data >= 17 && memcmp(data, "ALRIGROUP@APPMAKE", 17) == 0) {
        data += 17;
        while (data < json + len && *data != '{') data++;
    } else if (json + len - data >= 13 && memcmp(data, "ALRIGROUP@APP", 13) == 0) {
        data += 13;
        while (data < json + len && *data != '{') data++;
    }

    ar_app_manifest_t tmp;
    if (ar_manifest_parse(data, &tmp) != 0) return -1;
    if (tmp.name[0] == '\0') return -1;
    *m = tmp;
    return 0;
}

static int parse_extracted_manifest(const char *app_dir, ar_app_manifest_t *m) {
    char manifest_path[1024];
    char json[4096];

#ifdef _WIN32
    char pattern[1024];
    WIN32_FIND_DATAA ffd;
    HANDLE hFind;
    snprintf(pattern, sizeof(pattern), "%s\\*", app_dir);
    hFind = FindFirstFileA(pattern, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return -1;
    do {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const char *ext = strrchr(ffd.cFileName, '.');
        if (!ext || strcmp(ext, ".arappmake") != 0) continue;
        snprintf(manifest_path, sizeof(manifest_path), "%s\\%s", app_dir, ffd.cFileName);
        if (try_read_manifest(manifest_path, json, sizeof(json), m) == 0) {
            FindClose(hFind);
            return 0;
        }
    } while (FindNextFileA(hFind, &ffd) != 0);
    FindClose(hFind);

    hFind = FindFirstFileA(pattern, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return -1;
    do {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        snprintf(manifest_path, sizeof(manifest_path), "%s\\%s", app_dir, ffd.cFileName);
        if (try_read_manifest(manifest_path, json, sizeof(json), m) == 0) {
            FindClose(hFind);
            return 0;
        }
    } while (FindNextFileA(hFind, &ffd) != 0);
    FindClose(hFind);
#else
    DIR *d = opendir(app_dir);
    if (!d) return -1;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        const char *ext = strrchr(entry->d_name, '.');
        if (!ext || strcmp(ext, ".arappmake") != 0) continue;
        snprintf(manifest_path, sizeof(manifest_path), "%s/%s", app_dir, entry->d_name);
        if (try_read_manifest(manifest_path, json, sizeof(json), m) == 0) {
            closedir(d);
            return 0;
        }
    }
    rewinddir(d);
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        snprintf(manifest_path, sizeof(manifest_path), "%s/%s", app_dir, entry->d_name);
        if (try_read_manifest(manifest_path, json, sizeof(json), m) == 0) {
            closedir(d);
            return 0;
        }
    }
    closedir(d);
#endif

    return -1;
}

int ar_supervisor_prepare_app_envp(
    const ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    char ***out_envp,
    size_t *out_count) {
    if (!m || !out_envp || !out_count) {
        return -1;
    }
    *out_envp = NULL;
    *out_count = 0;

    if (m->secret_count <= 0) {
        return 0;
    }

    if (!ctx || !ctx->vault_configured || !ctx->vault_store) {
        return -1; /* Fail-closed: app declares secrets but vault is unconfigured */
    }

    const char *auth_keys[AR_MAX_SECRETS];
    int count = m->secret_count;
    if (count > AR_MAX_SECRETS) {
        return -1;
    }
    for (int i = 0; i < count; i++) {
        auth_keys[i] = m->secrets[i];
    }

    return alrios_vault_inject_envp_for_app(
        ctx->vault_store,
        ctx->vault_master_key,
        ctx->vault_master_key_len,
        m->name,
        auth_keys,
        (size_t)count,
        out_envp,
        out_count);
}

void ar_supervisor_free_app_envp(char **envp, size_t count) {
    if (envp) {
        alrios_vault_store_free_envp(envp, count);
    }
}

static int sec_validate_app_name_c(const char *name) {
#ifdef ALRIOS_HAS_RUST_SEC
    return alrios_sec_validate_app_name(name);
#else
    if (!name || !name[0] || name[0] == '.' || name[0] == '-') return -1;
    size_t len = strlen(name);
    if (len == 0 || len >= AR_APP_NAME_MAX) return -1;
    if (strstr(name, "..") != NULL) return -1;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return -1;
    }
    return 0;
#endif
}

static int sec_validate_secret_name_c(const char *name) {
#ifdef ALRIOS_HAS_RUST_SEC
    return alrios_sec_validate_secret_name(name);
#else
    if (!name || !name[0]) return -1;
    size_t len = strlen(name);
    if (len == 0 || len >= AR_SECRET_KEY_MAX) return -1;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || strstr(name, "..") != NULL) return -1;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return -1;
    }
    return 0;
#endif
}

void ar_supervisor_cleanup_app_secrets_dir(const char *secrets_dir) {
    if (!secrets_dir || secrets_dir[0] == '\0') return;
#ifndef _WIN32
    int dir_fd = open(secrets_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd >= 0) {
        DIR *d = fdopendir(dir_fd);
        if (d) {
            struct dirent *ent;
            while ((ent = readdir(d)) != NULL) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                    continue;
                }
                int fd = openat(dir_fd, ent->d_name, O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
                if (fd >= 0) {
                    struct stat st;
                    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 65536) {
                        unsigned char zeros[512];
                        memset(zeros, 0, sizeof(zeros));
                        off_t rem = st.st_size;
                        while (rem > 0) {
                            size_t chunk = (rem > (off_t)sizeof(zeros)) ? sizeof(zeros) : (size_t)rem;
                            ssize_t w = write(fd, zeros, chunk);
                            if (w <= 0) break;
                            rem -= (off_t)w;
                        }
                    }
                    close(fd);
                }
                (void)unlinkat(dir_fd, ent->d_name, 0);
            }
            closedir(d);
        } else {
            close(dir_fd);
        }
    }
    (void)rmdir(secrets_dir);
#else
    rm_rf(secrets_dir);
#endif
}

#ifndef _WIN32
static int ensure_restricted_dir_mode(const char *dir_path, mode_t mode,
                                      uint32_t target_uid, uint32_t target_gid,
                                      int apply_owner) {
    if (mkdir(dir_path, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    int fd = open(dir_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        close(fd);
        return -1;
    }
    if (fchmod(fd, mode) != 0) {
        close(fd);
        return -1;
    }
    if (apply_owner && geteuid() == 0 && target_uid > 0U) {
        if (fchown(fd, (uid_t)target_uid, (gid_t)target_gid) != 0) {
            close(fd);
            return -1;
        }
    }
    close(fd);
    return 0;
}

static int write_secret_file_0600(const char *dir_path, const char *secret_name,
                                  const unsigned char *data, size_t data_len,
                                  uint32_t target_uid, uint32_t target_gid) {
    char file_path[1280];
    int n = snprintf(file_path, sizeof(file_path), "%s/%s", dir_path, secret_name);
    if (n < 0 || (size_t)n >= sizeof(file_path)) {
        return -1;
    }
    (void)unlink(file_path);
    int fd = open(file_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return -1;
    }
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        (void)unlink(file_path);
        return -1;
    }
    size_t off = 0U;
    while (off < data_len) {
        ssize_t w = write(fd, data + off, data_len - off);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            (void)unlink(file_path);
            return -1;
        }
        off += (size_t)w;
    }
    if (geteuid() == 0 && target_uid > 0U) {
        if (fchown(fd, (uid_t)target_uid, (gid_t)target_gid) != 0) {
            close(fd);
            (void)unlink(file_path);
            return -1;
        }
    }
    close(fd);
    return 0;
}

static int read_disk_secret_0600(const char *path, unsigned char *out_buf, size_t cap, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    /* Enforce strict 0600 / 0400 permissions: reject group/other access */
    if ((st.st_mode & 0077) != 0) {
        close(fd);
        return -1;
    }
    if (st.st_size < 0 || (size_t)st.st_size > cap) {
        close(fd);
        return -1;
    }
    size_t total = 0U;
    while (total < (size_t)st.st_size) {
        ssize_t r = read(fd, out_buf + total, (size_t)st.st_size - total);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            OPENSSL_cleanse(out_buf, cap);
            return -1;
        }
        if (r == 0) break;
        total += (size_t)r;
    }
    close(fd);
    *out_len = total;
    return 0;
}
#endif

static int lookup_vault_env_buf(const char *env_buf, const char *key,
                                const char **out_val, size_t *out_val_len) {
    if (!env_buf || !key || !out_val || !out_val_len) return -1;
    size_t klen = strlen(key);
    const char *p = env_buf;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t line_len = nl ? (size_t)(nl - p) : strlen(p);
        if (line_len > klen && memcmp(p, key, klen) == 0 && p[klen] == '=') {
            *out_val = p + klen + 1U;
            *out_val_len = line_len - klen - 1U;
            return 0;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return -1;
}

int ar_supervisor_prepare_app_secrets_dir_named(
    const ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    const char *dir_leaf_name,
    uint32_t target_uid,
    uint32_t target_gid,
    char *out_secrets_dir,
    size_t out_secrets_dir_size) {
    if (!m || !out_secrets_dir || out_secrets_dir_size == 0U) {
        return -1;
    }
    out_secrets_dir[0] = '\0';

    if (m->secret_count <= 0) {
        return 0;
    }
    if (m->secret_count > AR_MAX_SECRETS) {
        return -1;
    }
    if (sec_validate_app_name_c(m->name) != 0) {
        return -1;
    }
    const char *leaf = (dir_leaf_name && dir_leaf_name[0] != '\0') ? dir_leaf_name : m->name;
    if (sec_validate_app_name_c(leaf) != 0) {
        return -1;
    }
    for (int i = 0; i < m->secret_count; i++) {
        if (sec_validate_secret_name_c(m->secrets[i]) != 0) {
            return -1;
        }
    }

#ifdef _WIN32
    (void)ctx;
    (void)target_uid;
    (void)target_gid;
    return -1;
#else
    char run_dir[1024];
    char base_dir[1024];
    ar_supervisor_get_run_dir(ctx, run_dir, (int)sizeof(run_dir));
    ar_supervisor_get_base_dir(ctx, base_dir, (int)sizeof(base_dir));
    (void)mkdir(run_dir, 0755);

    char secrets_root[1024];
    int n = snprintf(secrets_root, sizeof(secrets_root), "%s/secrets", run_dir);
    if (n < 0 || (size_t)n >= sizeof(secrets_root)) {
        return -1;
    }
    /* 0711: traverse-only for non-owner (no directory listing) so UID-isolated
     * child processes can reach their own 0700 <secrets_root>/<leaf> directory. */
    if (ensure_restricted_dir_mode(secrets_root, 0711, 0U, 0U, 0) != 0) {
        return -1;
    }

    char app_secrets_dir[1024];
    n = snprintf(app_secrets_dir, sizeof(app_secrets_dir), "%s/%s", secrets_root, leaf);
    if (n < 0 || (size_t)n >= sizeof(app_secrets_dir)) {
        return -1;
    }
    ar_supervisor_cleanup_app_secrets_dir(app_secrets_dir);
    if (ensure_restricted_dir_mode(app_secrets_dir, 0700, target_uid, target_gid, 1) != 0) {
        return -1;
    }

    /* Optional source 1: supervisor in-memory encrypted vault store */
    char *vault_buf = NULL;
    int have_vault_buf = 0;
    if (ctx && ctx->vault_configured && ctx->vault_store) {
        const size_t vault_buf_cap = 65536U;
        vault_buf = (char *)calloc(1, vault_buf_cap);
        if (!vault_buf) {
            ar_supervisor_cleanup_app_secrets_dir(app_secrets_dir);
            return -1;
        }
        const char *auth_keys[AR_MAX_SECRETS];
        for (int i = 0; i < m->secret_count; i++) {
            auth_keys[i] = m->secrets[i];
        }
        if (alrios_vault_decrypt_and_inject_for_app(
                ctx->vault_store,
                ctx->vault_master_key,
                ctx->vault_master_key_len,
                m->name,
                auth_keys,
                (size_t)m->secret_count,
                vault_buf,
                vault_buf_cap) == 0) {
            have_vault_buf = 1;
        }
    }

    /* Optional source 2: <data_dir>/secrets/<name> (strict 0600) */
    char data_secrets_dir[1024];
    data_secrets_dir[0] = '\0';
    if (access("/var/lib/alrios/data", F_OK) == 0) {
        char candidate[1024];
        n = snprintf(candidate, sizeof(candidate), "/var/lib/alrios/data/%s/secrets", m->name);
        if (n > 0 && (size_t)n < sizeof(candidate) && access(candidate, F_OK) == 0) {
            snprintf(data_secrets_dir, sizeof(data_secrets_dir), "%s", candidate);
        }
    }
    if (data_secrets_dir[0] == '\0' && base_dir[0] != '\0') {
        n = snprintf(data_secrets_dir, sizeof(data_secrets_dir), "%s/data/%s/secrets", base_dir, m->name);
        if (n < 0 || (size_t)n >= sizeof(data_secrets_dir)) {
            data_secrets_dir[0] = '\0';
        }
    }

    unsigned char disk_buf[65536];
    int rc = 0;
    for (int i = 0; i < m->secret_count; i++) {
        const char *key = m->secrets[i];
        const char *val_ptr = NULL;
        size_t val_len = 0U;
        int loaded = 0;

        if (have_vault_buf && lookup_vault_env_buf(vault_buf, key, &val_ptr, &val_len) == 0) {
            if (write_secret_file_0600(app_secrets_dir, key,
                                       (const unsigned char *)val_ptr, val_len,
                                       target_uid, target_gid) != 0) {
                rc = -1;
                break;
            }
            loaded = 1;
        }

        if (!loaded && data_secrets_dir[0] != '\0') {
            char disk_path[1280];
            n = snprintf(disk_path, sizeof(disk_path), "%s/%s", data_secrets_dir, key);
            if (n > 0 && (size_t)n < sizeof(disk_path)) {
                size_t disk_len = 0U;
                if (read_disk_secret_0600(disk_path, disk_buf, sizeof(disk_buf), &disk_len) == 0) {
                    int wrc = write_secret_file_0600(app_secrets_dir, key,
                                                     disk_buf, disk_len,
                                                     target_uid, target_gid);
                    OPENSSL_cleanse(disk_buf, sizeof(disk_buf));
                    if (wrc != 0) {
                        rc = -1;
                        break;
                    }
                    loaded = 1;
                }
            }
        }

        if (!loaded) {
            rc = -1; /* Fail-closed: declared secret missing or insecure permissions */
            break;
        }
    }

    OPENSSL_cleanse(disk_buf, sizeof(disk_buf));
    if (vault_buf) {
        OPENSSL_cleanse(vault_buf, 65536U);
        free(vault_buf);
    }

    if (rc != 0) {
        ar_supervisor_cleanup_app_secrets_dir(app_secrets_dir);
        return -1;
    }

    n = snprintf(out_secrets_dir, out_secrets_dir_size, "%s", app_secrets_dir);
    if (n < 0 || (size_t)n >= out_secrets_dir_size) {
        ar_supervisor_cleanup_app_secrets_dir(app_secrets_dir);
        return -1;
    }
    return 0;
#endif
}

int ar_supervisor_prepare_app_secrets_dir(
    const ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    uint32_t target_uid,
    uint32_t target_gid,
    char *out_secrets_dir,
    size_t out_secrets_dir_size) {
    return ar_supervisor_prepare_app_secrets_dir_named(
        ctx, m, m ? m->name : NULL, target_uid, target_gid,
        out_secrets_dir, out_secrets_dir_size);
}

int ar_supervisor_load_vault_from_files(
    ar_supervisor_context_t *ctx,
    const char *store_path,
    const char *key_path) {
    if (!ctx || !store_path || !key_path) return -1;
#ifdef _WIN32
    return -1;
#else
    unsigned char key_buf[32];
    size_t key_len = 0U;
    if (read_disk_secret_0600(key_path, key_buf, sizeof(key_buf), &key_len) != 0 || key_len == 0U) {
        OPENSSL_cleanse(key_buf, sizeof(key_buf));
        return -1;
    }
    alrios_vault_store_t loaded_store;
    memset(&loaded_store, 0, sizeof(loaded_store));
    if (alrios_vault_store_load_file(store_path, &loaded_store) != 0) {
        OPENSSL_cleanse(key_buf, sizeof(key_buf));
        return -1;
    }
    if (ctx->vault_store_owned) {
        alrios_vault_store_free(&ctx->owned_vault_store);
        ctx->vault_store_owned = 0;
    }
    ctx->owned_vault_store = loaded_store;
    ctx->vault_store_owned = 1;
    int rc = ar_supervisor_set_vault(ctx, &ctx->owned_vault_store, key_buf, key_len);
    OPENSSL_cleanse(key_buf, sizeof(key_buf));
    if (rc != 0) {
        alrios_vault_store_free(&ctx->owned_vault_store);
        ctx->vault_store_owned = 0;
        return -1;
    }
    return 0;
#endif
}

static void loader_spawn(ar_supervisor_context_t *ctx, loader_app_t *a) {
    char policy_reason[160];
    int policy_result;

    if (!a || a->package_path[0] == '\0') return;
    policy_result = ar_supervisor_policy_evaluate_package(
        ctx, a->package_path, policy_reason, sizeof(policy_reason));
    if (policy_result != ALRIOS_POLICY_OK) {
        app_record_failure(ctx, a, "POLICY", EACCES,
                           policy_reason[0] ? policy_reason : "policy rejected (fail-closed)");
        return;
    }

    char entry[AR_ENTRY_MAX];
    memset(entry, 0, sizeof(entry));
    if (a->m.runtime == AR_RUNTIME_NATIVE) {
        char platform[32];
        ar_platform_detect(platform, sizeof(platform));
        if (ar_manifest_get_platform_entry(&a->m, platform, entry, sizeof(entry)) != 0 ||
            entry[0] == '\0') {
            snprintf(entry, sizeof(entry), "%s", a->m.entry);
        }
    } else {
        snprintf(entry, sizeof(entry), "%s", a->m.entry);
    }

    if (ar_supervisor_verify_entrypoint_sha256(a->dir, entry, a->package_path) != 0) {
        app_record_failure(ctx, a, "INTEGRITY", EINVAL,
                           "entrypoint SHA-256 mismatch or invalid file");
        return;
    }

    if (a->m.requires_count > 0) {
        int missing = 0;
        char missing_name[AR_REQUIRE_MAX] = {0};
        for (int i = 0; i < a->m.requires_count; i++) {
            const char *req = a->m.requires[i];
            if (!ar_path_exists(req)) {
                if (!missing) alri_printf("\n");
                alri_printf("    " DIM "  needs:" RST " " RED "%s" RST " " DIM "(missing)" RST "\n", req);
                snprintf(missing_name, sizeof(missing_name), "%s", req);
                missing = 1;
            }
        }
        if (missing) {
            char detail[160];
            snprintf(detail, sizeof(detail), "required runtime/app \"%s\" is not registered", missing_name);
            app_record_failure(ctx, a, "REQUIRES", ENOENT, detail);
            return;
        }
    }

    switch (a->m.runtime) {
        case AR_RUNTIME_NATIVE:
            load_native(ctx, &a->m, a->dir, a);
            break;
        case AR_RUNTIME_PYTHON3:
        case AR_RUNTIME_NODE:
        case AR_RUNTIME_JAVA:
        case AR_RUNTIME_LUA:
        case AR_RUNTIME_RUBY:
        case AR_RUNTIME_GO:
            spawn_script(ctx, &a->m, a->dir, a);
            break;
        default:
            app_record_failure(ctx, a, "MANIFEST", EINVAL, "unknown runtime in manifest");
            break;
    }
}

static int is_autostart(const ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name) return 0;
    for (int i = 0; i < ctx->autostart_count; i++) {
        if (strcmp(ctx->autostart_apps[i], name) == 0) return 1;
    }
    return 0;
}

static int app_priority(const char *name) {
    if (!name) return 10;
    if (strcmp(name, "ardb") == 0) return 1;
    if (strcmp(name, "arauth") == 0) return 2;
    if (strcmp(name, "arapiauth") == 0) return 3;
    if (strcmp(name, "arcdn") == 0) return 4;
    if (strcmp(name, "arenterprise") == 0) return 5;
    if (strcmp(name, "home-web") == 0 || strcmp(name, "home.web") == 0 || strcmp(name, "alrigroup-web") == 0 || strcmp(name, "alrigroup.web") == 0) return 6;
    if (strcmp(name, "detroit-web") == 0 || strcmp(name, "detroit.web") == 0) return 7;
    return 10;
}

static void process_app(ar_supervisor_context_t *ctx,
                        const char *app_dir,
                        const char *package_path,
                        int phase) {
    ar_app_manifest_t m;
    if (parse_extracted_manifest(app_dir, &m) != 0) {
        if (phase == 0) {
            alri_printf("    " YLW "!" RST " No valid manifest in " DIM "%s" RST "\n", app_dir);
        }
        return;
    }

    if (phase == 0) {
        if (m.is_runtime) {
            const char *rt_str = "unknown";
            switch (m.runtime) {
                case AR_RUNTIME_NATIVE:  rt_str = "native";  break;
                case AR_RUNTIME_PYTHON3: rt_str = "python3"; break;
                case AR_RUNTIME_NODE:    rt_str = "node";    break;
                case AR_RUNTIME_JAVA:    rt_str = "java";    break;
                case AR_RUNTIME_LUA:     rt_str = "lua";     break;
                case AR_RUNTIME_RUBY:    rt_str = "ruby";    break;
                case AR_RUNTIME_GO:      rt_str = "go";      break;
                default: break;
            }
            alri_printf("    " DIM "├─" RST " " BLD "%-20s" RST " (" CYN "%s" RST ")", m.name, rt_str);
            register_runtime(&m, app_dir);
        }
        return;
    }

    if (m.is_runtime) return;

    if (phase == 1) {
        if (m.service_count > 0) {
            alri_printf("    " DIM "├─" RST " " BLD "%-20s" RST " (" CYN "native" RST ")", m.name);
            loader_app_t *a = ar_supervisor_register_app(ctx, &m, app_dir, package_path);
            if (a) {
                a->is_native_service = 1;
                loader_spawn(ctx, a);
            }
        }
        return;
    }

    if (phase == 2) {
        if (m.service_count > 0) return;

        const char *rt_str = "unknown";
        switch (m.runtime) {
            case AR_RUNTIME_NATIVE:  rt_str = "native";  break;
            case AR_RUNTIME_PYTHON3: rt_str = "python3"; break;
            case AR_RUNTIME_NODE:    rt_str = "node";    break;
            case AR_RUNTIME_JAVA:    rt_str = "java";    break;
            case AR_RUNTIME_LUA:     rt_str = "lua";     break;
            case AR_RUNTIME_RUBY:    rt_str = "ruby";    break;
            case AR_RUNTIME_GO:      rt_str = "go";      break;
            default: break;
        }
        alri_printf("    " DIM "├─" RST " " BLD "%-20s" RST " (" CYN "%s" RST ")", m.name, rt_str);

        loader_app_t *a = ar_supervisor_register_app(ctx, &m, app_dir, package_path);
        if (!a) { alri_printf(" " RED "x" RST " registry full\n"); return; }
        if (ctx && ctx->refresh_scan) {
            alri_printf(" " DIM "(list updated)" RST "\n");
            return;
        }
        if (!is_autostart(ctx, m.name)) {
            alri_printf(" " DIM "(autostart off)" RST "\n");
            return;
        }
        alri_printf(" " GRN "✓" RST " queued (prio %d)\n", app_priority(m.name));
    }
}

static void scan_arapp_file(ar_supervisor_context_t *ctx,
                            const char *arapp_path,
                            const char *apps_dir,
                            const char *subdir_name,
                            int phase) {
    (void)subdir_name;
    char cache_dir[1024];
    const char *base = strrchr(arapp_path, '/');
#ifdef _WIN32
    if (!base) base = strrchr(arapp_path, '\\');
#endif
    if (!base) base = arapp_path; else base++;
    snprintf(cache_dir, sizeof(cache_dir), "%s/../programfiles/%s",
             apps_dir, base);
    char *dot = strrchr(cache_dir, '.');
    if (dot) *dot = '\0';

    char parent[1024];
    strncpy(parent, cache_dir, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = '\0';
    char *sep = strrchr(parent, '/');
#ifdef _WIN32
    if (!sep) sep = strrchr(parent, '\\');
#endif
    if (sep) {
        *sep = '\0';
#ifdef _WIN32
        CreateDirectoryA(parent, NULL);
#else
        mkdir(parent, 0755);
#endif
    }

    if (!is_cache_fresh(ctx, arapp_path, cache_dir)) {
        char reason[160] = {0};
        int prc = ar_supervisor_policy_evaluate_package(ctx, arapp_path, reason, sizeof(reason));
        if (prc != ALRIOS_POLICY_OK) {
            alri_printf("    " RED "x" RST " Refusing unverified package extraction: " DIM "%s" RST " (%s)\n",
                        arapp_path, reason[0] ? reason : "policy rejected");
            return;
        }
        extract_arapp(arapp_path, cache_dir);
    } else {
        alri_printf("    " DIM "→ cache fresh" RST " %s\n", cache_dir);
    }

    char app_name[128];
    strncpy(app_name, base, sizeof(app_name) - 1);
    app_name[sizeof(app_name) - 1] = '\0';
    char *dot2 = strrchr(app_name, '.');
    if (dot2) *dot2 = '\0';
    process_app(ctx, cache_dir, arapp_path, phase);
}

#ifndef _WIN32
static int is_dir_path(const char *path) {
    struct stat st;
    return (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
}
#endif

void ar_supervisor_get_apps_dir(const ar_supervisor_context_t *ctx, char *buf, int size) {
    if (!buf || size <= 0) return;
    if (ctx && ctx->apps_dir[0] != '\0') {
        snprintf(buf, (size_t)size, "%s", ctx->apps_dir);
        return;
    }
#ifdef _WIN32
    GetModuleFileNameA(NULL, buf, size);
    char *p = strrchr(buf, '\\');
    if (p) *p = '\0';
    snprintf(buf + strlen(buf), (size_t)(size - (int)strlen(buf)), "\\apps");
#else
    char link[32] = "/proc/self/exe";
    ssize_t len = readlink(link, buf, (size_t)(size - 1));
    if (len < 0) { snprintf(buf, (size_t)size, "apps"); return; }
    buf[len] = '\0';
    char *p = strrchr(buf, '/');
    if (p) *p = '\0';
    snprintf(buf + strlen(buf), (size_t)(size - (int)strlen(buf)), "/apps");
#endif
}

void ar_supervisor_get_run_dir(const ar_supervisor_context_t *ctx, char *buf, int size) {
    if (!buf || size <= 0) return;
    if (ctx && ctx->run_dir[0] != '\0') {
        snprintf(buf, (size_t)size, "%s", ctx->run_dir);
        return;
    }
#ifdef _WIN32
    GetModuleFileNameA(NULL, buf, size);
    char *p = strrchr(buf, '\\');
    if (p) *p = '\0';
    snprintf(buf + strlen(buf), (size_t)(size - (int)strlen(buf)), "\\run");
#else
    char link[32] = "/proc/self/exe";
    ssize_t len = readlink(link, buf, (size_t)(size - 1));
    if (len < 0) { snprintf(buf, (size_t)size, "run"); return; }
    buf[len] = '\0';
    char *p = strrchr(buf, '/');
    if (p) *p = '\0';
    snprintf(buf + strlen(buf), (size_t)(size - (int)strlen(buf)), "/run");
#endif
}

void ar_supervisor_get_base_dir(const ar_supervisor_context_t *ctx, char *buf, int size) {
    if (!buf || size <= 0) return;
    if (ctx && ctx->base_dir[0] != '\0') {
        snprintf(buf, (size_t)size, "%s", ctx->base_dir);
        return;
    }
#ifdef _WIN32
    GetModuleFileNameA(NULL, buf, size);
    char *p = strrchr(buf, '\\');
    if (p) *p = '\0';
#else
    char link[32] = "/proc/self/exe";
    ssize_t len = readlink(link, buf, (size_t)(size - 1));
    if (len < 0) { snprintf(buf, (size_t)size, "."); return; }
    buf[len] = '\0';
    char *p = strrchr(buf, '/');
    if (p) *p = '\0';
#endif
}

void ar_supervisor_get_autostart_path(const ar_supervisor_context_t *ctx, char *buf, int size) {
    if (!buf || size <= 0) return;
    ar_supervisor_get_base_dir(ctx, buf, size);
#ifdef _WIN32
    snprintf(buf + strlen(buf), (size_t)(size - (int)strlen(buf)), "\\autostart.cfg");
#else
    snprintf(buf + strlen(buf), (size_t)(size - (int)strlen(buf)), "/autostart.cfg");
#endif
}

void ar_supervisor_load_autostart(ar_supervisor_context_t *ctx) {
    if (!ctx) return;
    char path[1024];
    ar_supervisor_get_autostart_path(ctx, path, sizeof(path));
    ctx->autostart_count = 0;

    char buf[4096];
    if (read_file(path, buf, sizeof(buf)) < 0) return;

    char *line = buf;
    while (line && *line && ctx->autostart_count < AR_MAX_APPS) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p && *p != '#') {
            char *end = p + strlen(p);
            while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
            *end = '\0';
            if (*p) {
                snprintf(ctx->autostart_apps[ctx->autostart_count], AR_APP_NAME_MAX, "%s", p);
                ctx->autostart_count++;
            }
        }
        line = nl ? nl + 1 : NULL;
    }
}

void ar_supervisor_spawn_autostart_priority(ar_supervisor_context_t *ctx) {
    if (!ctx) return;
    ar_supervisor_load_autostart(ctx);
    for (int p = 1; p <= 10; p++) {
        for (int i = 0; i < ctx->app_count; i++) {
            if (ctx->apps[i].is_native_service) continue;
            if (app_priority(ctx->apps[i].name) == p) {
                if (is_autostart(ctx, ctx->apps[i].name) && ctx->apps[i].state == APP_STOPPED) {
                    alri_printf("    " DIM "⚡ Booting (" CYN "priority %d" RST "): " BLD "%s" RST "\n",
                                p, ctx->apps[i].name);
                    loader_spawn(ctx, &ctx->apps[i]);
                    if (p <= 3) ar_sleep_ms(150);
                    else ar_sleep_ms(50);
                }
            }
        }
    }
}

int ar_supervisor_autostart_add(ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name || !name[0]) return -1;
    if (is_autostart(ctx, name)) return 0;
    char path[1024];
    ar_supervisor_get_autostart_path(ctx, path, sizeof(path));
    FILE *f = fopen(path, "a");
    if (!f) return -1;
    fprintf(f, "%s\n", name);
    fclose(f);
    ar_supervisor_load_autostart(ctx);
    return 0;
}

int ar_supervisor_autostart_del(ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name || !name[0]) return -1;
    char path[1024];
    ar_supervisor_get_autostart_path(ctx, path, sizeof(path));
    char buf[4096];
    if (read_file(path, buf, sizeof(buf)) < 0) return -1;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        char *end = p + strlen(p);
        while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
        *end = '\0';
        int skip = 0;
        if (*p && *p != '#' && strcmp(p, name) == 0)
            skip = 1;
        if (!skip)
            fprintf(f, "%s%s", line, nl ? "\n" : "");
        line = nl ? nl + 1 : NULL;
    }
    fclose(f);
    ar_supervisor_load_autostart(ctx);
    return 0;
}

void ar_supervisor_overlay_storage(ar_supervisor_context_t *ctx,
                                   const char *apps_dir,
                                   const char *app_name,
                                   const char *tmpdir) {
    (void)ctx;
    if (!apps_dir || !app_name || !tmpdir) return;
    char storage_dir[1024];
    snprintf(storage_dir, sizeof(storage_dir), "%s/../storage/%s", apps_dir, app_name);
#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", storage_dir);
    WIN32_FIND_DATAA ffd;
    HANDLE hFind = FindFirstFileA(pattern, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(ffd.cFileName, ".") == 0 || strcmp(ffd.cFileName, "..") == 0) continue;
        char src[1024], dst[1024];
        snprintf(src, sizeof(src), "%s\\%s", storage_dir, ffd.cFileName);
        snprintf(dst, sizeof(dst), "%s\\%s", tmpdir, ffd.cFileName);
        FILE *in = fopen(src, "rb");
        if (!in) continue;
        FILE *out = fopen(dst, "wb");
        if (!out) { fclose(in); continue; }
        unsigned char buf[4096];
        int n;
        while ((n = (int)fread(buf, 1, sizeof(buf), in)) > 0)
            fwrite(buf, 1, (size_t)n, out);
        fclose(out);
        fclose(in);
    } while (FindNextFileA(hFind, &ffd) != 0);
    FindClose(hFind);
#else
    DIR *sd = opendir(storage_dir);
    if (!sd) return;
    struct dirent *entry;
    while ((entry = readdir(sd)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char src[1024], dst[1024];
        snprintf(src, sizeof(src), "%s/%s", storage_dir, entry->d_name);
        snprintf(dst, sizeof(dst), "%s/%s", tmpdir, entry->d_name);
        FILE *in = fopen(src, "rb");
        if (!in) continue;
        FILE *out = fopen(dst, "wb");
        if (!out) { fclose(in); continue; }
        unsigned char buf[4096];
        int n;
        while ((n = (int)fread(buf, 1, sizeof(buf), in)) > 0)
            fwrite(buf, 1, (size_t)n, out);
        fclose(out);
        fclose(in);
    }
    closedir(sd);
#endif
}

void ar_supervisor_scan_phase(ar_supervisor_context_t *ctx, const char *apps_dir, int phase) {
    if (!ctx || !apps_dir) return;

    if (!ctx->proc_group)
        ctx->proc_group = ar_process_group_create();

    if (phase == 2)
        ar_supervisor_load_autostart(ctx);

    if (phase == 0) {
        alri_printf("    " DIM "Scanning:" RST " %s\n", apps_dir);
    }

#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", apps_dir);
    WIN32_FIND_DATAA ffd;
    HANDLE hFind = FindFirstFileA(pattern, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) {
        if (phase == 0) alri_printf("    " DIM "(no apps found)" RST "\n");
        return;
    }
    do {
        if (strcmp(ffd.cFileName, ".") == 0 || strcmp(ffd.cFileName, "..") == 0) continue;
        char full_path[1024];
        snprintf(full_path, sizeof(full_path), "%s\\%s", apps_dir, ffd.cFileName);

        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char subpattern[1024];
            snprintf(subpattern, sizeof(subpattern), "%s\\*", full_path);
            WIN32_FIND_DATAA subffd;
            HANDLE hSub = FindFirstFileA(subpattern, &subffd);
            if (hSub != INVALID_HANDLE_VALUE) {
                do {
                    if (strcmp(subffd.cFileName, ".") == 0 || strcmp(subffd.cFileName, "..") == 0) continue;
                    char sub_full[1024];
                    snprintf(sub_full, sizeof(sub_full), "%s\\%s", full_path, subffd.cFileName);
                    if (!(subffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && has_arapp_header(sub_full)) {
                        scan_arapp_file(ctx, sub_full, apps_dir, ffd.cFileName, phase);
                    }
                } while (FindNextFileA(hSub, &subffd) != 0);
                FindClose(hSub);
            }
        } else if (has_arapp_header(full_path)) {
            scan_arapp_file(ctx, full_path, apps_dir, NULL, phase);
        }
    } while (FindNextFileA(hFind, &ffd) != 0);
    FindClose(hFind);
#else
    DIR *d = opendir(apps_dir);
    if (!d) {
        if (phase == 0) alri_printf("    " RED "x" RST " Cannot open: %s\n", apps_dir);
        return;
    }

    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char full_path[1024];
        snprintf(full_path, sizeof(full_path), "%s/%s", apps_dir, entry->d_name);

        if (is_dir_path(full_path)) {
            char subdir[1024];
            snprintf(subdir, sizeof(subdir), "%s/%s", apps_dir, entry->d_name);
            DIR *sd = opendir(subdir);
            if (!sd) continue;
            struct dirent *sub;
            while ((sub = readdir(sd)) != NULL) {
                if (sub->d_name[0] == '.') continue;
                char sub_full[1024];
                snprintf(sub_full, sizeof(sub_full), "%s/%s", subdir, sub->d_name);
                if (!is_dir_path(sub_full) && has_arapp_header(sub_full)) {
                    scan_arapp_file(ctx, sub_full, apps_dir, entry->d_name, phase);
                }
            }
            closedir(sd);
        } else if (has_arapp_header(full_path)) {
            scan_arapp_file(ctx, full_path, apps_dir, NULL, phase);
        }
    }
    closedir(d);
#endif
}

void ar_supervisor_scan(ar_supervisor_context_t *ctx, const char *apps_dir) {
    ar_supervisor_scan_phase(ctx, apps_dir, 0);
    ar_supervisor_scan_phase(ctx, apps_dir, 1);
}

void ar_supervisor_set_temp_dir(ar_supervisor_context_t *ctx, const char *base_dir) {
    if (!ctx || !base_dir || ctx->temp_dir_count >= AR_SUPERVISOR_MAX_TEMP_DIRS) return;
#ifdef _WIN32
    snprintf(ctx->temp_dirs[ctx->temp_dir_count], sizeof(ctx->temp_dirs[0]), "%s\\..\\tmp", base_dir);
#else
    snprintf(ctx->temp_dirs[ctx->temp_dir_count], sizeof(ctx->temp_dirs[0]), "%s/../tmp", base_dir);
#endif
    ctx->temp_dir_count++;
}

void *ar_supervisor_get_proc_group(const ar_supervisor_context_t *ctx) {
    return ctx ? ctx->proc_group : NULL;
}

void ar_supervisor_cleanup_temp(ar_supervisor_context_t *ctx) {
    if (!ctx) return;
    for (int i = 0; i < ctx->temp_dir_count; i++) {
        if (ctx->temp_dirs[i][0])
            rm_rf(ctx->temp_dirs[i]);
    }
    ctx->temp_dir_count = 0;
}

static const char *app_state_str(const loader_app_t *a) {
    if (!a) return "UNKNOWN";
    if (a->is_native_service) {
        switch (ar_svc_status(a->name)) {
            case SVC_RUNNING: return "RUNNING";
            case SVC_CRASHED: return "CRASHED";
            default: return "STOPPED";
        }
    }
    switch (a->state) {
        case APP_RUNNING: return "RUNNING";
        case APP_CRASHED: return "CRASHED";
        default: return "STOPPED";
    }
}

loader_app_t *ar_supervisor_find_app(ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name) return NULL;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    for (int i = 0; i < ctx->app_count; i++) {
        if (strcmp(ctx->apps[i].name, name) == 0) {
            loader_app_t *a = &ctx->apps[i];
            if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
            return a;
        }
    }
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
    return NULL;
}

loader_app_t *ar_supervisor_register_app(
    ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    const char *app_dir,
    const char *package_path) {
    if (!ctx || !m || !package_path) return NULL;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    for (int i = 0; i < ctx->app_count; i++) {
        if (strcmp(ctx->apps[i].name, m->name) == 0) {
            strncpy(ctx->apps[i].dir, app_dir ? app_dir : "", sizeof(ctx->apps[i].dir) - 1);
            ctx->apps[i].dir[sizeof(ctx->apps[i].dir) - 1] = '\0';
            strncpy(ctx->apps[i].package_path, package_path,
                    sizeof(ctx->apps[i].package_path) - 1);
            ctx->apps[i].package_path[sizeof(ctx->apps[i].package_path) - 1] = '\0';
            ctx->apps[i].m = *m;
            loader_app_t *existing = &ctx->apps[i];
            if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
            return existing;
        }
    }
    if (ctx->app_count >= AR_MAX_APPS) {
        if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
        return NULL;
    }
    loader_app_t *a = &ctx->apps[ctx->app_count++];
    memset(a, 0, sizeof(*a));
    snprintf(a->name, sizeof(a->name), "%s", m->name);
    snprintf(a->dir, sizeof(a->dir), "%s", app_dir ? app_dir : "");
    snprintf(a->package_path, sizeof(a->package_path), "%s", package_path);
    a->m = *m;
    a->state = APP_STOPPED;
    a->stdout_pipe_fd = -1;
    a->stderr_pipe_fd = -1;
    a->stdout_log_fd = -1;
    a->stderr_log_fd = -1;
    ar_ringbuf_init(&a->ringbuf);
    ar_watchdog_init(&a->watchdog, &ctx->watchdog_cfg);
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
    return a;
}

int ar_supervisor_update_app_process(
    ar_supervisor_context_t *ctx,
    const char *name,
    int new_pid,
    const char *new_dir) {
    if (!ctx || !name) return -1;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    for (int i = 0; i < ctx->app_count; i++) {
        if (strcmp(ctx->apps[i].name, name) == 0) {
            ctx->apps[i].pid = new_pid;
            ctx->apps[i].state = APP_RUNNING;
            if (new_dir && new_dir[0]) {
                snprintf(ctx->apps[i].dir, sizeof(ctx->apps[i].dir), "%s", new_dir);
            }
            if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
            return 0;
        }
    }
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
    return -1;
}

int ar_supervisor_start_app(ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name) return -1;
    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) return -1;
    if (a->is_native_service) {
        char policy_reason[160];
        int policy_result;

        if (ar_svc_status(name) == SVC_RUNNING) return 0;
        policy_result = ar_supervisor_policy_evaluate_package(
            ctx, a->package_path, policy_reason, sizeof(policy_reason));
        if (policy_result != ALRIOS_POLICY_OK) {
            app_record_failure(ctx, a, "POLICY", EACCES,
                               policy_reason[0] ? policy_reason : "policy rejected (fail-closed)");
            return -1;
        }
        if (ar_svc_start(name) != 0) {
            app_record_failure(ctx, a, "SPAWN", EIO, "native service start failed");
            return -1;
        }
        return 0;
    }
    if (a->state == APP_RUNNING) return 0;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    a->pid = 0;
    a->state = APP_STOPPED;
    a->last_start_stage[0] = '\0';
    a->last_start_errno = 0;
    a->last_error[0] = '\0';
    ar_watchdog_reset(&a->watchdog);
    ar_ringbuf_reset(&a->ringbuf);
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
    loader_spawn(ctx, a);
    return (a->state == APP_RUNNING) ? 0 : -1;
}

int ar_supervisor_stop_app(ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name) return -1;
    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) return -1;
    if (a->is_native_service) {
        if (ar_svc_status(name) != SVC_RUNNING) return 0;
        return (ar_svc_stop(name) == 0) ? 0 : -1;
    }
    if (a->state == APP_STOPPED && a->pid <= 0) return 0;
    if (a->pid > 0) {
        (void)ar_process_signal(a->pid, AR_PROCESS_SIGNAL_TERM, 1);
        (void)ar_process_signal(a->pid, AR_PROCESS_SIGNAL_TERM, 0);
        int stopped = 0;
        for (int i = 0; i < 30; i++) {
            if (ar_process_wait_nohang(a->pid) != 0) {
                stopped = 1;
                break;
            }
            ar_sleep_ms(30);
        }
        if (!stopped) {
            (void)ar_process_signal(a->pid, AR_PROCESS_SIGNAL_KILL, 1);
            (void)ar_process_signal(a->pid, AR_PROCESS_SIGNAL_KILL, 0);
            for (int i = 0; i < 15; i++) {
                if (ar_process_wait_nohang(a->pid) != 0) break;
                ar_sleep_ms(20);
            }
        }
    }
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    drain_app_pipes(a);
    close_app_pipes(a);
    if (a->secrets_dir[0] != '\0') {
        ar_supervisor_cleanup_app_secrets_dir(a->secrets_dir);
        a->secrets_dir[0] = '\0';
    }
    ar_watchdog_reset(&a->watchdog);
    a->pid = 0;
    a->state = APP_STOPPED;
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
    return 0;
}

int ar_supervisor_restart_app(ar_supervisor_context_t *ctx, const char *name) {
    if (!ctx || !name) return -1;
    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) return -1;
    if (a->is_native_service) {
        char policy_reason[160];

        if (ar_supervisor_policy_evaluate_package(ctx, a->package_path, policy_reason,
                                                   sizeof(policy_reason)) !=
            ALRIOS_POLICY_OK) {
            app_record_failure(ctx, a, "POLICY", EACCES,
                               policy_reason[0] ? policy_reason : "policy rejected (fail-closed)");
            return -1;
        }
        if (ar_svc_restart(name) != 0) {
            app_record_failure(ctx, a, "SPAWN", EIO, "native service restart failed");
            return -1;
        }
        return 0;
    }
    ar_supervisor_stop_app(ctx, name);
    ar_sleep_ms(100);
    return ar_supervisor_start_app(ctx, name);
}

int ar_supervisor_list_apps(ar_supervisor_context_t *ctx, char *out, int size) {
    if (!ctx || !out || size <= 0) return -1;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    int used = 0;
    for (int i = 0; i < ctx->app_count; i++) {
        int n = snprintf(out + used, (size_t)(size - used), "%s %s pid=%d %s\n",
                         ctx->apps[i].name, app_state_str(&ctx->apps[i]), ctx->apps[i].pid,
                         ctx->apps[i].is_native_service ? "svc" : "app");
        if (n <= 0 || used + n >= size) break;
        used += n;
    }
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
    return used;
}

int ar_supervisor_status_app(ar_supervisor_context_t *ctx, const char *name, char *out, int size) {
    if (!ctx || !name) return -1;
    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) return -1;
    if (out && size > 0)
        snprintf(out, (size_t)size, "%s", app_state_str(a));
    return 0;
}

int ar_supervisor_status_detail_app(ar_supervisor_context_t *ctx, const char *name,
                                    char *out, int size) {
    if (!ctx || !name || !out || size <= 0) return -1;
    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) return -1;

    const char *runtime = "unknown";
    switch (a->m.runtime) {
        case AR_RUNTIME_NATIVE: runtime = "native"; break;
        case AR_RUNTIME_PYTHON3: runtime = "python3"; break;
        case AR_RUNTIME_NODE: runtime = "node"; break;
        case AR_RUNTIME_JAVA: runtime = "java"; break;
        case AR_RUNTIME_LUA: runtime = "lua"; break;
        case AR_RUNTIME_RUBY: runtime = "ruby"; break;
        case AR_RUNTIME_GO: runtime = "go"; break;
        default: break;
    }

    snprintf(out, (size_t)size,
             "APP: %s\n"
             "STATE: %s\n"
             "PID: %d\n"
             "RUNTIME: %s\n"
             "MANIFEST: %s\n"
             "ENTRY: %s\n"
             "LAST_STAGE: %s\n"
             "LAST_ERRNO: %d (%s)\n"
             "LAST_ERROR: %s\n",
             a->name, app_state_str(a), a->pid, runtime,
             a->package_path[0] ? a->package_path : "(none)",
             a->m.entry[0] ? a->m.entry : "(none)",
             a->last_start_stage[0] ? a->last_start_stage : "-",
             a->last_start_errno,
             strerror(a->last_start_errno > 0 ? a->last_start_errno : 0),
             a->last_error[0] ? a->last_error : "-");
    return 0;
}

int ar_supervisor_get_app_failure(ar_supervisor_context_t *ctx, const char *name,
                                  char *stage, size_t stage_size, int *error_code,
                                  char *detail, size_t detail_size) {
    if (!ctx || !name) return -1;
    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) return -1;

    if (stage && stage_size > 0)
        snprintf(stage, stage_size, "%s",
                 a->last_start_stage[0] ? a->last_start_stage : "UNKNOWN");
    if (error_code) *error_code = a->last_start_errno;
    if (detail && detail_size > 0)
        snprintf(detail, detail_size, "%s",
                 a->last_error[0] ? a->last_error : "unknown failure");
    return 0;
}

static void doctor_add(char *out, int size, int *used, const char *fmt, ...) {
    va_list ap;
    int avail;
    int written;

    if (!out || !used || *used >= size - 1) return;
    avail = size - *used;
    va_start(ap, fmt);
    written = vsnprintf(out + *used, (size_t)avail, fmt, ap);
    va_end(ap);
    if (written < 0) return;
    if (written >= avail) {
        *used = size - 1;
    } else {
        *used += written;
    }
}

static int doctor_port_free(unsigned short port) {
#ifdef _WIN32
    (void)port;
    return 1;
#else
    int fd;
    int rc;
    struct sockaddr_in addr;

    if (port == 0) return 1;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return rc == 0;
#endif
}

int ar_supervisor_doctor_app(ar_supervisor_context_t *ctx, const char *name,
                             char *out, int size) {
    if (!ctx || !name || !out || size <= 0) return -1;
    out[0] = '\0';

    loader_app_t *a = ar_supervisor_find_app(ctx, name);
    if (!a) {
        snprintf(out, (size_t)size, "app '%s': NOT FOUND in the supervisor registry\n", name);
        return -1;
    }

    int used = 0;
    int issues = 0;
    const char *runtime = "unknown";
    char entry[AR_ENTRY_MAX] = {0};
    char entry_path[1024] = {0};
    char runtime_path[1024] = {0};

    switch (a->m.runtime) {
        case AR_RUNTIME_NATIVE: runtime = "native"; break;
        case AR_RUNTIME_PYTHON3: runtime = "python3"; break;
        case AR_RUNTIME_NODE: runtime = "node"; break;
        case AR_RUNTIME_JAVA: runtime = "java"; break;
        case AR_RUNTIME_LUA: runtime = "lua"; break;
        case AR_RUNTIME_RUBY: runtime = "ruby"; break;
        case AR_RUNTIME_GO: runtime = "go"; break;
        default: break;
    }

    doctor_add(out, size, &used, "ALRIOS doctor — %s\n", a->name);
    doctor_add(out, size, &used, "  manifest : %s (%s v%s)\n",
               a->package_path[0] ? a->package_path : "(none)",
               a->m.name[0] ? a->m.name : name,
               a->m.version[0] ? a->m.version : "?");
    doctor_add(out, size, &used, "  runtime  : %s\n", runtime);

    if (a->m.runtime == AR_RUNTIME_NATIVE) {
        char platform[32];
        ar_platform_detect(platform, sizeof(platform));
        if (ar_manifest_get_platform_entry(&a->m, platform, entry, sizeof(entry)) != 0 ||
            entry[0] == '\0') {
            snprintf(entry, sizeof(entry), "%s", a->m.entry);
        }
    } else {
        snprintf(entry, sizeof(entry), "%s", a->m.entry);
    }

#ifdef _WIN32
    snprintf(entry_path, sizeof(entry_path), "%s\\%s", a->dir, entry);
#else
    snprintf(entry_path, sizeof(entry_path), "%s/%s", a->dir, entry);
#endif

    if (entry[0] && access(entry_path, R_OK) == 0) {
        doctor_add(out, size, &used, "  entry    : [ok] %s\n", entry_path);
    } else {
        doctor_add(out, size, &used, "  entry    : [fail] missing or unreadable: %s\n", entry_path);
        issues++;
    }

    if (a->m.runtime == AR_RUNTIME_NATIVE) {
        doctor_add(out, size, &used, "  resolve  : [ok] native binary\n");
    } else if (runtime[0] != 'u' && ar_path_resolve(runtime, runtime_path, sizeof(runtime_path)) == 0) {
        doctor_add(out, size, &used, "  resolve  : [ok] %s -> %s\n", runtime, runtime_path);
    } else {
        doctor_add(out, size, &used, "  resolve  : [fail] runtime \"%s\" not found in PATH\n", runtime);
        issues++;
    }

    if (ar_supervisor_verify_entrypoint_sha256(a->dir, entry, a->package_path) == 0) {
        doctor_add(out, size, &used, "  integrity: [ok] entrypoint SHA-256 matches package\n");
    } else {
        doctor_add(out, size, &used, "  integrity: [fail] entrypoint SHA-256 mismatch or invalid file\n");
        issues++;
    }

    if (a->m.requires_count > 0) {
        for (int i = 0; i < a->m.requires_count; i++) {
            const char *req = a->m.requires[i];
            if (ar_path_exists(req)) {
                doctor_add(out, size, &used, "  requires : [ok] %s\n", req);
            } else {
                doctor_add(out, size, &used, "  requires : [fail] %s is not registered\n", req);
                issues++;
            }
        }
    } else {
        doctor_add(out, size, &used, "  requires : [ok] none\n");
    }

    char policy_reason[160] = {0};
    if (ar_supervisor_policy_evaluate_package(ctx, a->package_path, policy_reason,
                                              sizeof(policy_reason)) == ALRIOS_POLICY_OK) {
        doctor_add(out, size, &used, "  policy   : [ok]\n");
    } else {
        doctor_add(out, size, &used, "  policy   : [fail] %s\n",
                   policy_reason[0] ? policy_reason : "rejected (fail-closed)");
        issues++;
    }

    char data_dir[1024] = {0};
    if (access("/var/lib/alrios/data", F_OK) == 0) {
        snprintf(data_dir, sizeof(data_dir), "/var/lib/alrios/data/%s", a->name);
    } else {
        snprintf(data_dir, sizeof(data_dir), "%s%cdata%c%s", ctx->base_dir,
                 PATH_SEP, PATH_SEP, a->name);
    }
    if (access(data_dir, F_OK) == 0) {
        if (access(data_dir, W_OK) == 0)
            doctor_add(out, size, &used, "  data     : [ok] %s (writable)\n", data_dir);
        else {
            doctor_add(out, size, &used, "  data     : [fail] %s is not writable\n", data_dir);
            issues++;
        }
    } else {
        doctor_add(out, size, &used, "  data     : [ok] %s (created on start)\n", data_dir);
    }

    if (a->state != APP_RUNNING) {
        for (int i = 0; i < a->m.net_rule_count; i++) {
            if (a->m.net_rules[i].kind != AR_NET_RULE_LISTEN) continue;
            unsigned short port = a->m.net_rules[i].port;
            if (doctor_port_free(port))
                doctor_add(out, size, &used, "  port     : [ok] %u is free\n", (unsigned)port);
            else {
                doctor_add(out, size, &used, "  port     : [fail] %u is already in use\n", (unsigned)port);
                issues++;
            }
        }
    } else {
        doctor_add(out, size, &used, "  port     : [skip] app is running\n");
    }

    if (a->last_start_stage[0]) {
        doctor_add(out, size, &used,
                   "  last_err : %s (errno %d: %s) — %s\n",
                   a->last_start_stage, a->last_start_errno,
                   strerror(a->last_start_errno > 0 ? a->last_start_errno : 0),
                   a->last_error[0] ? a->last_error : "-");
    }

    doctor_add(out, size, &used, "  verdict  : %s (%d issue%s)\n",
               issues == 0 ? "READY" : "FAILED", issues, issues == 1 ? "" : "s");
    return issues == 0 ? 0 : -1;
}

void ar_supervisor_reap_apps(ar_supervisor_context_t *ctx) {
    if (!ctx) return;
    uint64_t now_ms = ar_time_ms();
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    for (int i = 0; i < ctx->app_count; i++) {
        loader_app_t *a = &ctx->apps[i];
        if (a->is_native_service) continue;
        if (a->state == APP_RUNNING && a->pid > 0) {
            drain_app_pipes(a);
            int code = 0;
            if (ar_process_wait_status(a->pid, &code) != 0) {
                handle_app_termination(ctx, a, code);
            }
        }
        if (a->state == APP_CRASHED &&
            !a->watchdog.circuit_open &&
            ar_watchdog_should_restart(&a->watchdog, now_ms)) {
            ar_watchdog_mark_restarted(&a->watchdog);
            if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
            loader_spawn(ctx, a);
            if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
        }
    }
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
}

void ar_supervisor_stop_all(ar_supervisor_context_t *ctx) {
    if (!ctx) return;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);

    for (int i = 0; i < ctx->app_count; i++) {
        if (!ctx->apps[i].is_native_service && ctx->apps[i].pid > 0) {
            (void)ar_process_signal(ctx->apps[i].pid, AR_PROCESS_SIGNAL_TERM, 0);
        }
    }

    for (int i = 0; i < ctx->app_count; i++) {
        if (ctx->apps[i].is_native_service) {
            char n[AR_APP_NAME_MAX];
            strncpy(n, ctx->apps[i].name, sizeof(n) - 1);
            n[sizeof(n) - 1] = '\0';
            if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
            ar_svc_stop(n);
            if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
        }
    }

    for (int t = 0; t < 15; t++) {
        int all_gone = 1;
        for (int i = 0; i < ctx->app_count; i++) {
            if (!ctx->apps[i].is_native_service && ctx->apps[i].pid > 0) {
                if (ar_process_wait_nohang(ctx->apps[i].pid) == 0) {
                    all_gone = 0;
                } else {
                    ctx->apps[i].pid = 0;
                    ctx->apps[i].state = APP_STOPPED;
                }
            }
        }
        if (all_gone) break;
        ar_sleep_ms(20);
    }

    for (int i = 0; i < ctx->app_count; i++) {
        if (!ctx->apps[i].is_native_service && ctx->apps[i].pid > 0) {
            (void)ar_process_signal(ctx->apps[i].pid, AR_PROCESS_SIGNAL_KILL, 0);
            (void)ar_process_wait_nohang(ctx->apps[i].pid);
            ctx->apps[i].pid = 0;
            ctx->apps[i].state = APP_STOPPED;
        }
        close_app_pipes(&ctx->apps[i]);
        if (ctx->apps[i].secrets_dir[0] != '\0') {
            ar_supervisor_cleanup_app_secrets_dir(ctx->apps[i].secrets_dir);
            ctx->apps[i].secrets_dir[0] = '\0';
        }
    }
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
}

static void loader_prune_missing(ar_supervisor_context_t *ctx, const char *apps_dir) {
    if (!ctx) return;
    if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);
    for (int i = 0; i < ctx->app_count; ) {
        loader_app_t *a = &ctx->apps[i];
        if (a->is_native_service) { i++; continue; }

        char base[256];
        strncpy(base, a->dir, sizeof(base) - 1);
        base[sizeof(base) - 1] = '\0';
        char *slash = strrchr(base, '/');
#ifdef _WIN32
        if (!slash) slash = strrchr(base, '\\');
#endif
        const char *stem = slash ? slash + 1 : base;
        if (!stem[0]) { i++; continue; }

        char path[1024];
        snprintf(path, sizeof(path), "%s/%s.arapp", apps_dir, stem);
        if (file_exists(path)) { i++; continue; }

        char n[AR_APP_NAME_MAX];
        strncpy(n, a->name, sizeof(n) - 1);
        n[sizeof(n) - 1] = '\0';
        int running = (a->state == APP_RUNNING || a->pid > 0);
        if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
        if (running) ar_supervisor_stop_app(ctx, n);
        if (ctx->app_mutex) ar_mutex_lock(ctx->app_mutex);

        if (i < ctx->app_count - 1) ctx->apps[i] = ctx->apps[ctx->app_count - 1];
        memset(&ctx->apps[ctx->app_count - 1], 0, sizeof(ctx->apps[0]));
        ctx->app_count--;
    }
    if (ctx->app_mutex) ar_mutex_unlock(ctx->app_mutex);
}

int ar_supervisor_power_reload(ar_supervisor_context_t *ctx) {
    if (!ctx) return -1;
    ar_supervisor_stop_all(ctx);

    char apps_dir[1024];
    ar_supervisor_get_apps_dir(ctx, apps_dir, sizeof(apps_dir));

    alri_printf("  " BLD "Reload" RST " " DIM "force re-extracting and reloading user apps..." RST "\n");
    ctx->force_extract = 1;
    ar_supervisor_scan_phase(ctx, apps_dir, 1);

    ar_svc_start_all();

    ar_supervisor_scan_phase(ctx, apps_dir, 2);
    ctx->force_extract = 0;

    ar_supervisor_spawn_autostart_priority(ctx);
    return 0;
}

int ar_supervisor_refresh(ar_supervisor_context_t *ctx) {
    if (!ctx) return -1;
    char apps_dir[1024];
    ar_supervisor_get_apps_dir(ctx, apps_dir, sizeof(apps_dir));

    ar_supervisor_load_autostart(ctx);
    alri_printf("  " BLD "Refresh" RST " " DIM "re-scanning apps (list only)..." RST "\n");
    ctx->refresh_scan = 1;
    ar_supervisor_scan_phase(ctx, apps_dir, 2);
    ctx->refresh_scan = 0;

    loader_prune_missing(ctx, apps_dir);
    return 0;
}
