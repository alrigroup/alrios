/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#include "zip.h"
#include "arapp_parser.h"
#include "alrios/manifest/arapp_standard.h"
#include <alrios/platform/aros_hal.h>
#include "alrios/armake/package_v2.h"
#include "alrios/package/arapp_v2.h"
#include "alrios/package/arpkg.h"
#include "alrios/package/index.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>

#ifdef _WIN32
    #include <windows.h>
    #include <direct.h>
    #include <io.h>
    #define SEPARATOR '\\'
    #define OTHER_SEP '/'
    #define mkdir_p_(p) _mkdir(p)
    #define remove_file_(p) _unlink(p)
    #define remove_dir_(p) _rmdir(p)
#else
    #include <dirent.h>
    #include <unistd.h>
    #include <sys/stat.h>
    #include <limits.h>
    #include <errno.h>
    #include <ctype.h>
    #define SEPARATOR '/'
    #define OTHER_SEP '\\'
    #define mkdir_p_(p) mkdir(p, 0755)
    #define remove_file_(p) unlink(p)
    #define remove_dir_(p) rmdir(p)
#endif

static int safe_exec_shell(const char *cmd) {
#ifdef _WIN32
    const char *comspec = getenv("COMSPEC");
    char *const argv[] = {(char *)(comspec ? comspec : "cmd.exe"), "/D", "/S", "/C", (char *)cmd, NULL};
    int pid = ar_process_create(argv[0], argv);
#else
    char *const argv[] = {"/bin/sh", "-c", (char *)cmd, NULL};
    int pid = ar_process_create(argv[0], argv);
#endif
    if (pid <= 0) return -1;
    return ar_process_wait(pid);
}

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int make_absolute_path(const char *path, char *out, size_t out_cap) {
    if (!path || !out || out_cap == 0U) return -1;
#ifdef _WIN32
    DWORD n = GetFullPathNameA(path, (DWORD)out_cap, out, NULL);
    if (n == 0 || n >= out_cap) return -1;
    return 0;
#else
    char resolved[PATH_MAX];
    if (realpath(path, resolved)) {
        snprintf(out, out_cap, "%s", resolved);
        return 0;
    }
    if (errno == ENOENT) {
        char parent[PATH_MAX];
        char *last;
        snprintf(parent, sizeof(parent), "%s", path);
        last = strrchr(parent, SEPARATOR);
        if (last) {
            *last = '\0';
            if (parent[0] == '\0') snprintf(parent, sizeof(parent), "%c", SEPARATOR);
            if (!realpath(parent, resolved)) return -1;
            snprintf(out, out_cap, "%s%c%s", resolved, SEPARATOR, last + 1);
            return 0;
        }
    }
    return -1;
#endif
}

static int path_is_within_root(const char *path, const char *root) {
    size_t root_len;
    if (!path || !root || !path[0] || !root[0]) return 0;
    root_len = strlen(root);
    if (strncmp(path, root, root_len) != 0) return 0;
    return path[root_len] == '\0' || path[root_len] == SEPARATOR;
}

static int armake_enable_packaging_fs_boundary(const char *manifest_dir,
                                               const char *packaging_dir,
                                               const char *output_path) {
#ifndef _WIN32
    char manifest_abs[PATH_MAX];
    char packaging_abs[PATH_MAX];
    char output_abs[PATH_MAX];
    char output_parent[PATH_MAX];
    const char *read_roots[2];
    const char *write_roots[2];
    size_t read_count = 0U;
    size_t write_count = 0U;
    char *last;

    if (make_absolute_path(manifest_dir, manifest_abs, sizeof(manifest_abs)) != 0 ||
        make_absolute_path(packaging_dir ? packaging_dir : manifest_dir, packaging_abs, sizeof(packaging_abs)) != 0 ||
        make_absolute_path(output_path, output_abs, sizeof(output_abs)) != 0) {
        return -1;
    }

    snprintf(output_parent, sizeof(output_parent), "%s", output_abs);
    last = strrchr(output_parent, SEPARATOR);
    if (!last) {
        return -1;
    }
    if (last == output_parent) {
        output_parent[1] = '\0';
    } else {
        *last = '\0';
    }

    read_roots[read_count++] = manifest_abs;
    if (!path_is_within_root(packaging_abs, manifest_abs) &&
        !path_is_within_root(manifest_abs, packaging_abs)) {
        read_roots[read_count++] = packaging_abs;
    }

    write_roots[write_count++] = output_parent;
    if (path_is_within_root(output_abs, manifest_abs)) {
        write_roots[write_count++] = manifest_abs;
    }
    return ar_fs_restrict_to_paths(read_roots, read_count, write_roots, write_count);
#else
    (void)manifest_dir;
    (void)packaging_dir;
    (void)output_path;
    return -ENOTSUP;
#endif
}

static int armake_try_enable_packaging_fs_boundary(const char *manifest_dir,
                                                   const char *packaging_dir,
                                                   const char *output_path) {
    int rc = armake_enable_packaging_fs_boundary(manifest_dir, packaging_dir, output_path);
    if (rc == 0) {
        return 0;
    }
    if (rc == -ENOTSUP || rc == -EINVAL || rc == -EPERM || rc == -EACCES) {
        printf("[AVISO] Isolamento Landlock indisponivel para empacotamento (rc=%d); usando validacao canonica de caminhos.\n", rc);
        return 0;
    }
    return rc;
}

static void mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == SEPARATOR) {
            *p = '\0';
            mkdir_p_(tmp);
            *p = SEPARATOR;
        }
    }
    mkdir_p_(tmp);
}

static void print_usage(void) {
    printf("ALRIOS App Packager (multi-OS) — como o GCC, procura o manifesto no diretorio atual\n");
    printf("Busca por: ALRIGROUP@APPMAKE header, *.arappmake, *.armake (legado)\n");
    printf("Usage:\n");
    printf("  armake [--target <os>] [--universal]       Build .arapp from manifest in current dir\n");
    printf("  armake build [dir] [output] [--target <os>|--universal]\n");
    printf("  armake buildapp -s <SRC> -o <OUT>          Build .arapp (-o apps => arcore/apps/)\n");
    printf("  armake pack <dir> <output.arapp>          Pack directory into .arapp (Proprietary ARPKG v3)\n");
    printf("         options: --encrypt --passphrase <p>  Encrypt payload with AES-256-GCM\n");
    printf("                  --cloud-app <id>            Mark package as cloud-license bound\n");
    printf("                  --legacy-zip                Use legacy zip container\n");
    printf("  armake extract <file.arapp> <dir>          Extract .arapp (supports normal & encrypted)\n");
    printf("         options: --passphrase <p>            Passphrase for encrypted packages\n");
    printf("  armake list <file.arapp>                   List contents of .arapp\n");
    printf("  armake header <file>                       Prepend ALRIGROUP@APP header\n");
    printf("  armake snapshot <dir> [-o <file>]          Map tree BEFORE compiling (cleanup base)\n");
    printf("  armake cleanup <dir> -f <file>             Remove build residue AFTER compiling\n");
    printf("  armake package-v2 --manifest <json> --payload <file> --out <file.arapp> [options]\n");
    printf("  armake index --dir <dir> --out <file> --key <key_file>\n");
    printf("\n");
    printf("  index options:      --dir <directory>     Directory to index\n");
    printf("                      --out <manifest_file> Output .arapp.index file\n");
    printf("                      --key <private_key>   Ed25519 private key (file/raw/hex/pem)\n");
    printf("\n");
    printf("  package-v2 options: --arch <x86_64|aarch64|riscv64>\n");
    printf("                      --profile <enterprise|performance>\n");
    printf("                      --issued-at <uint64> --expires-at <uint64>\n");
    printf("  package-v2 is deterministic, unsigned, DevMode-only, and never accepts key options.\n");
    printf("\n");
    printf("  --target <os>   (windows|linux)  Default: auto-detect\n");
    printf("  --universal     Inclui files + files_windows + files_linux (para runtimes)\n");
    printf("  Manifest fields: files (comum), files_windows, files_linux\n");
}

static void normalize_path(char *path) {
    for (; *path; path++)
        if (*path == OTHER_SEP) *path = SEPARATOR;
}

/* --- Directory walker (platform-independent interface) --- */
typedef struct {
#ifdef _WIN32
    HANDLE          hFind;
    WIN32_FIND_DATAA ffd;
    int             first;
#else
    DIR            *dir;
    struct dirent  *entry;
#endif
    char            base[1024];
} walker_t;

static int walker_open(walker_t *w, const char *base) {
    memset(w, 0, sizeof(*w));
    strncpy(w->base, base, sizeof(w->base) - 1);
    normalize_path(w->base);
    /* remove trailing separator */
    int len = (int)strlen(w->base);
    if (len > 0 && w->base[len-1] == SEPARATOR)
        w->base[len-1] = '\0';

#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", w->base);
    w->hFind = FindFirstFileA(pattern, &w->ffd);
    if (w->hFind == INVALID_HANDLE_VALUE) return -1;
    w->first = 1;
#else
    w->dir = opendir(base);
    if (!w->dir) return -1;
#endif
    return 0;
}

static int walker_next(walker_t *w, char *relpath, int *is_dir) {
#ifdef _WIN32
    while (1) {
        if (w->first) {
            w->first = 0;
        } else {
            if (!FindNextFileA(w->hFind, &w->ffd)) return 0;
        }
        if (strcmp(w->ffd.cFileName, ".") == 0 || strcmp(w->ffd.cFileName, "..") == 0)
            continue;
        snprintf(relpath, 1024, "%s", w->ffd.cFileName);
        *is_dir = (w->ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        return 1;
    }
#else
    while ((w->entry = readdir(w->dir)) != NULL) {
        if (strcmp(w->entry->d_name, ".") == 0 || strcmp(w->entry->d_name, "..") == 0)
            continue;
        snprintf(relpath, 1024, "%s", w->entry->d_name);
        *is_dir = (w->entry->d_type == DT_DIR) ? 1 : 0;
        return 1;
    }
    return 0;
#endif
}

static void walker_close(walker_t *w) {
#ifdef _WIN32
    if (w->hFind != INVALID_HANDLE_VALUE) FindClose(w->hFind);
#else
    if (w->dir) closedir(w->dir);
#endif
}

static int is_abs_path(const char *p);

static int should_skip(const char *name) {
    if (strcmp(name, "CMakeLists.txt") == 0 || strcmp(name, "CMakeCache.txt") == 0)
        return 1;
    const char *ext = strrchr(name, '.');
    if (ext) {
        if (strcmp(ext, ".cmake") == 0 || strcmp(ext, ".pdb") == 0 ||
            strcmp(ext, ".ilk") == 0 || strcmp(ext, ".obj") == 0 ||
            strcmp(ext, ".lib") == 0 || strcmp(ext, ".exp") == 0 ||
            strcmp(ext, ".idb") == 0 || strcmp(ext, ".user") == 0 ||
            strcmp(ext, ".suo") == 0)
            return 1;
    }
    return 0;
}

static int is_private_key_material_name(const char *name) {
    const char *ext;
    if (!name || !name[0]) return 1;
    if (strstr(name, "..") != NULL) return 1;
    if (strstr(name, "id_rsa") != NULL || strstr(name, "id_ed25519") != NULL) return 1;
    if (strstr(name, "private") != NULL || strstr(name, "secret") != NULL) return 1;
    ext = strrchr(name, '.');
    if (!ext) return 0;
    return strcmp(ext, ".pem") == 0 || strcmp(ext, ".key") == 0 ||
           strcmp(ext, ".p12") == 0 || strcmp(ext, ".pfx") == 0;
}

static int validate_manifest_relative_path(const char *file) {
    if (!file || !file[0]) return -1;
    if (is_abs_path(file)) return -1;
    if (file[0] == '/' || file[0] == '\\') return -1;
    if (strstr(file, "..") != NULL) return -1;
    if (is_private_key_material_name(file)) return -2;
    return 0;
}

static int validate_pack_file_path(const char *root, const char *file) {
    char fullpath[PATH_MAX];
    char abs_path[PATH_MAX];
    char abs_root[PATH_MAX];
    int rc;
    if (validate_manifest_relative_path(file) != 0) return -1;
    snprintf(fullpath, sizeof(fullpath), "%s%c%s", root, SEPARATOR, file);
    rc = make_absolute_path(root, abs_root, sizeof(abs_root));
    if (rc != 0) return -1;
    rc = make_absolute_path(fullpath, abs_path, sizeof(abs_path));
    if (rc != 0) return -1;
    if (!path_is_within_root(abs_path, abs_root)) return -1;
    return 0;
}

static long file_size(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long s = ftell(f);
    fclose(f);
    return s;
}

static unsigned file_hash(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned h = 2166136261u;
    unsigned char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h ^= buf[i];
            h *= 16777619u;
        }
    }
    fclose(f);
    return h;
}

static int stream_file_to_zip(FILE *file, zip_writer_t *zip, size_t size) {
    unsigned char buffer[4096];
    size_t remaining = size;

    while (remaining > 0U) {
        size_t chunk = remaining > sizeof(buffer) ? sizeof(buffer) : remaining;
        size_t count = fread(buffer, 1U, chunk, file);
        if (count != chunk) return -1;
        if (zip_write(zip, buffer, (int)count) != 0) return -1;
        remaining -= count;
    }
    return 0;
}

static int is_cache_busting_eligible(const char *name) {
    if (!name) return 0;
    const char *ext = strrchr(name, '.');
    if (!ext) return 0;
    if (strcmp(ext, ".arweb") == 0 ||
        strcmp(ext, ".js") == 0 ||
        strcmp(ext, ".css") == 0 ||
        strcmp(ext, ".wasm") == 0) {
        return 1;
    }
    return 0;
}

static int already_has_hash(const char *name, const char *ext) {
    if (!name || !ext || ext <= name + 9) return 0;
    if (*(ext - 9) != '.') return 0;
    for (int i = 8; i >= 1; i--) {
        char c = *(ext - i);
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return 0;
    }
    return 1;
}

static void pack_cache_busting_alias(zip_writer_t *z, const char *fullpath, const char *zipname) {
    const char *ext = strrchr(zipname, '.');
    if (!ext || !is_cache_busting_eligible(zipname) || already_has_hash(zipname, ext)) {
        return;
    }

    FILE *f = fopen(fullpath, "rb");
    if (!f) return;

    unsigned h = file_hash(fullpath);
    char hashed_name[1024];
    size_t base_len = (size_t)(ext - zipname);
    snprintf(hashed_name, sizeof(hashed_name), "%.*s.%08x%s", (int)base_len, zipname, h, ext);

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0 || zip_add_entry(z, hashed_name, ZIP_METHOD_STORED) != 0 ||
        stream_file_to_zip(f, z, (size_t)size) != 0) {
        fclose(f);
        return;
    }
    fclose(f);
    printf("  \033[1;35m[ARWE-CACHE-BUSTING]\033[0m %s -> \033[1;32m%s\033[0m (Cloudflare immutable asset)\n", zipname, hashed_name);
}

static int walk_dir(const char *base, const char *rel_prefix,
                    zip_writer_t *z, char *path_buf, int path_size) {
    walker_t w;
    if (walker_open(&w, base) != 0) return 0;

    char name[1024];
    int is_dir;
    while (walker_next(&w, name, &is_dir)) {
        if (is_dir && (strcmp(name, ".git") == 0 || strcmp(name, ".svn") == 0)) continue;
        if (is_private_key_material_name(name)) continue;
        if (!is_dir && should_skip(name)) continue;
        char fullpath[1024];
        snprintf(fullpath, sizeof(fullpath), "%s%c%s", base, SEPARATOR, name);

        char zipname[1024];
        if (rel_prefix && rel_prefix[0]) {
            snprintf(zipname, sizeof(zipname), "%s/%s", rel_prefix, name);
        } else {
            snprintf(zipname, sizeof(zipname), "%s", name);
        }

        if (is_dir) {
            /* add a directory entry (trailing /) */
            char dirname[1024];
            snprintf(dirname, sizeof(dirname), "%s/", zipname);
            zip_add_entry(z, dirname, ZIP_METHOD_STORED);
            walk_dir(fullpath, zipname, z, path_buf, path_size);
        } else {
            FILE *f = fopen(fullpath, "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);

            if (size < 0 || zip_add_entry(z, zipname, ZIP_METHOD_STORED) != 0 ||
                stream_file_to_zip(f, z, (size_t)size) != 0) {
                fclose(f);
                walker_close(&w);
                return -1;
            }
            fclose(f);
            pack_cache_busting_alias(z, fullpath, zipname);
        }
    }
    walker_close(&w);
    return 0;
}

/* --- Snapshot & build-residue cleanup ------------------------------------ */
/* Before running build.command, armake records "what was here" (paths, sizes,
   content hashes). After the build it removes only what was ADDED during the
   build and REPORTS (but keeps) any pre-existing file that was MODIFIED. */

#define SNAP_PATH_MAX 1024
#define RM_CAP 16384

typedef struct {
    char path[SNAP_PATH_MAX];
    int  is_dir;
    long size;
    unsigned hash;
} snap_entry_t;

typedef struct {
    char path[2048];
    int  is_dir;
} rm_entry_t;

static snap_entry_t *g_snap = NULL;
static int g_snap_count = 0;
static char g_appdir[SNAP_PATH_MAX] = {0};
static rm_entry_t g_rm[RM_CAP];
static int g_rm_count = 0;

static int is_abs_path(const char *p);
static int is_abs_path(const char *p) {
#ifdef _WIN32
    return (p[0] && p[1] == ':') || p[0] == '\\' || p[0] == '/';
#else
    return p[0] == '/';
#endif
}

static void set_g_appdir(const char *dir) {
    char cwd[SNAP_PATH_MAX];
#ifdef _WIN32
    if (!_getcwd(cwd, sizeof(cwd))) cwd[0] = '\0';
#else
    if (!getcwd(cwd, sizeof(cwd))) cwd[0] = '\0';
#endif
    if (is_abs_path(dir)) {
        snprintf(g_appdir, sizeof(g_appdir), "%s", dir);
    } else if (cwd[0]) {
        snprintf(g_appdir, sizeof(g_appdir), "%s%c%s", cwd, SEPARATOR, dir);
    } else {
        snprintf(g_appdir, sizeof(g_appdir), "%s", dir);
    }
}

static int is_build_artifact(const char *name) {
    /* dirs that are never source: always treated as build output */
    static const char *dirs[] = {
        "node_modules", ".next", ".cache", "__pycache__", ".venv", "dist", NULL
    };
    for (int i = 0; dirs[i]; i++)
        if (strcmp(name, dirs[i]) == 0) return 1;
    return 0;
}

static void snap_dir(const char *dir, const char *rel_prefix,
                     snap_entry_t **arr, int *count) {
    walker_t w;
    if (walker_open(&w, dir) != 0) return;

    char name[1024];
    int is_dir;
    while (walker_next(&w, name, &is_dir)) {
        if (is_dir && (strcmp(name, ".git") == 0 || strcmp(name, ".svn") == 0))
            continue;
        if (is_dir && is_build_artifact(name))
            continue;

        char rel[2048];
        if (rel_prefix && rel_prefix[0])
            snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, name);
        else
            snprintf(rel, sizeof(rel), "%s", name);

        snap_entry_t *e = (snap_entry_t *)realloc(*arr, (*count + 1) * sizeof(**arr));
        if (!e) break;
        *arr = e;
        memset(&(*arr)[*count], 0, sizeof((*arr)[*count]));
        snprintf((*arr)[*count].path, sizeof((*arr)[*count].path), "%s", rel);
        (*arr)[*count].is_dir = is_dir;
        int idx = (*count)++;

        if (is_dir) {
            char sub[2048];
            snprintf(sub, sizeof(sub), "%s%c%s", dir, SEPARATOR, name);
            snap_dir(sub, rel, arr, count);
        } else {
            char full[2048];
            snprintf(full, sizeof(full), "%s%c%s", dir, SEPARATOR, name);
            (*arr)[idx].size = file_size(full);
            (*arr)[idx].hash = file_hash(full);
        }
    }
    walker_close(&w);
}

static int in_snapshot(const char *rel, snap_entry_t *out) {
    for (int i = 0; i < g_snap_count; i++) {
        if (strcmp(g_snap[i].path, rel) == 0) {
            *out = g_snap[i];
            return 1;
        }
    }
    return 0;
}

static void rm_tree(const char *path) {
    walker_t w;
    if (walker_open(&w, path) != 0) {
#ifdef _WIN32
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
#endif
        remove_file_(path);
        return;
    }
    char name[1024];
    int is_dir;
    while (walker_next(&w, name, &is_dir)) {
        char full[2048];
        snprintf(full, sizeof(full), "%s%c%s", path, SEPARATOR, name);
#ifdef _WIN32
        SetFileAttributesA(full, FILE_ATTRIBUTE_NORMAL);
#endif
        if (is_dir)
            rm_tree(full);
        else
            remove_file_(full);
    }
    walker_close(&w);
#ifdef _WIN32
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
#endif
    remove_dir_(path);
}

static void scan_for_added(const char *dir, const char *rel, int *changed) {
    walker_t w;
    if (walker_open(&w, dir) != 0) return;

    char name[1024];
    int is_dir;
    while (walker_next(&w, name, &is_dir)) {
        if (is_dir && (strcmp(name, ".git") == 0 || strcmp(name, ".svn") == 0))
            continue;
        if (strcmp(name, ".armake-snapshot") == 0)
            continue;

        char child_rel[2048];
        if (rel && rel[0])
            snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, name);
        else
            snprintf(child_rel, sizeof(child_rel), "%s", name);

        snap_entry_t before;
        if (in_snapshot(child_rel, &before)) {
            if (is_dir) {
                char child_full[2048];
                snprintf(child_full, sizeof(child_full), "%s%c%s", dir, SEPARATOR, name);
                scan_for_added(child_full, child_rel, changed);
            } else {
                char child_full[2048];
                snprintf(child_full, sizeof(child_full), "%s%c%s", dir, SEPARATOR, name);
                if (before.size != file_size(child_full) || before.hash != file_hash(child_full)) {
                    printf("  [AVISO] Alterado durante o build: %s\n", child_rel);
                    (*changed)++;
                }
            }
        } else if (g_rm_count < RM_CAP) {
            snprintf(g_rm[g_rm_count].path, sizeof(g_rm[g_rm_count].path), "%s", child_rel);
            g_rm[g_rm_count].is_dir = is_dir;
            g_rm_count++;
        }
    }
    walker_close(&w);
}

static void cleanup_and_report(void) {
    if (!g_snap || !g_appdir[0]) return;
    int changed = 0;
    g_rm_count = 0;
    scan_for_added(g_appdir, "", &changed);

    int removed = 0;
    for (int i = 0; i < g_rm_count; i++) {
        char full[2048];
        snprintf(full, sizeof(full), "%s%c%s", g_appdir, SEPARATOR, g_rm[i].path);
        if (g_rm[i].is_dir) {
            rm_tree(full);
            printf("  [LIMPOU] %s/ (gerado no build)\n", g_rm[i].path);
        } else {
            remove_file_(full);
            printf("  [LIMPOU] %s (gerado no build)\n", g_rm[i].path);
        }
        removed++;
    }
    if (removed > 0)
        printf("  [LIMPOU] %d entrada(s) adicionada(s) pelo build\n", removed);
    if (changed > 0)
        printf("  [AVISO] %d arquivo(s) preexistente(s) alterado(s) pelo build (mantidos)\n", changed);
}

static void on_signal(int sig) {
    cleanup_and_report();
    fflush(stdout);
    fflush(stderr);
    signal(sig, SIG_DFL);
    _exit(128 + sig);
}

/* --- Snapshot/cleanup standalone commands (Windows build wrapper) --------- */
/* armake snapshot <dir> [-o <file>]  → map the tree BEFORE compiling
   armake cleanup  <dir> -f <file>    → remove build residue AFTER compiling  */

static int save_snapshot_file(const char *file) {
    FILE *f = fopen(file, "wb");
    if (!f) return -1;
    for (int i = 0; i < g_snap_count; i++)
        fprintf(f, "%s\t%d\t%ld\t%u\n", g_snap[i].path, g_snap[i].is_dir,
                g_snap[i].size, g_snap[i].hash);
    fclose(f);
    return 0;
}

static int load_snapshot_file(const char *file) {
    FILE *f = fopen(file, "rb");
    if (!f) return -1;
    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0) continue;

        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1 = '\0';
        char *t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        *t2 = '\0';
        char *t3 = strchr(t2 + 1, '\t');
        if (!t3) continue;
        *t3 = '\0';

        snap_entry_t *e = (snap_entry_t *)realloc(g_snap, (g_snap_count + 1) * sizeof(*g_snap));
        if (!e) { fclose(f); return -1; }
        g_snap = e;
        memset(&g_snap[g_snap_count], 0, sizeof(g_snap[g_snap_count]));
        snprintf(g_snap[g_snap_count].path, sizeof(g_snap[g_snap_count].path), "%s", line);
        g_snap[g_snap_count].is_dir = atoi(t1 + 1);
        g_snap[g_snap_count].size = atol(t2 + 1);
        g_snap[g_snap_count].hash = (unsigned)strtoul(t3 + 1, NULL, 10);
        g_snap_count++;
    }
    fclose(f);
    return 0;
}

static int cmd_snapshot(int argc, char **argv) {
    const char *dir = ".";
    const char *out = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            out = argv[++i];
        else if (argv[i][0] == '-') {
            printf("[ERRO] Opcao desconhecida: %s\n", argv[i]);
            return 1;
        } else {
            dir = argv[i];
        }
    }

    g_snap_count = 0;
    g_snap = NULL;
    snap_dir(dir, "", &g_snap, &g_snap_count);
    if (g_snap_count <= 0) {
        printf("[SNAPSHOT] Nada mapeado em: %s\n", dir);
        return 1;
    }

    char buf[2048];
    if (!out) {
        snprintf(buf, sizeof(buf), "%s%c.armake-snapshot", dir, SEPARATOR);
        out = buf;
    }

    if (save_snapshot_file(out) != 0) {
        printf("[ERRO] Nao foi possivel gravar snapshot: %s\n", out);
        return 1;
    }
    printf("[SNAPSHOT] %d entrada(s) mapeadas de %s -> %s\n", g_snap_count, dir, out);
    return 0;
}

static int cmd_cleanup(int argc, char **argv) {
    const char *dir = ".";
    const char *file = NULL;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-f") == 0 && i + 1 < argc)
            file = argv[++i];
        else if (argv[i][0] == '-') {
            printf("[ERRO] Opcao desconhecida: %s\n", argv[i]);
            return 1;
        } else {
            dir = argv[i];
        }
    }
    if (!file) { print_usage(); return 1; }

    g_snap_count = 0;
    g_snap = NULL;
    if (load_snapshot_file(file) != 0) {
        printf("[LIMPOU] Snapshot ausente (%s), nada a limpar\n", file);
        return 0;
    }

    set_g_appdir(dir);
    printf("[LIMPOU] Comparando %s com o snapshot de %d entrada(s)...\n", dir, g_snap_count);
    cleanup_and_report();
    return 0;
}

static int cmd_pack(int argc, char **argv) {
    if (argc < 4) { print_usage(); return 1; }
    const char *input_dir = argv[2];
    const char *output = argv[3];
    int do_encrypt = 0;
    const char *passphrase = NULL;
    const char *cloud_app = NULL;
    const char *cloud_tenant = NULL;
    int legacy_zip = 0;

    for (int i = 4; i < argc; i++) {
        if (strcmp(argv[i], "--encrypt") == 0 || strcmp(argv[i], "-e") == 0) {
            do_encrypt = 1;
        } else if ((strcmp(argv[i], "--passphrase") == 0 || strcmp(argv[i], "-p") == 0) && i + 1 < argc) {
            passphrase = argv[++i];
        } else if (strcmp(argv[i], "--cloud-app") == 0 && i + 1 < argc) {
            cloud_app = argv[++i];
            do_encrypt = 1;
        } else if (strcmp(argv[i], "--cloud-tenant") == 0 && i + 1 < argc) {
            cloud_tenant = argv[++i];
        } else if (strcmp(argv[i], "--legacy-zip") == 0) {
            legacy_zip = 1;
        }
    }

    if (do_encrypt) {
        if (!passphrase || passphrase[0] == '\0') {
            printf("[ERRO] Modo --encrypt requer senha via --passphrase <senha>\n");
            return 1;
        }
        int rc = arpkg_pack_encrypted(input_dir, output, passphrase, cloud_app, cloud_tenant);
        if (rc != 0) {
            printf("[ERRO] Falha ao criar pacote ARPKG v3 criptografado: %s\n", output);
            return 1;
        }
        printf("[OK] Pacote proprietario ARPKG v3 CIFRADO (AES-256-GCM) criado: %s\n", output);
        return 0;
    }

    if (!legacy_zip) {
        int rc = arpkg_pack_normal(input_dir, output);
        if (rc != 0) {
            printf("[ERRO] Falha ao criar pacote ARPKG v3 normal: %s\n", output);
            return 1;
        }
        printf("[OK] Pacote proprietario ARPKG v3 NORMAL criado: %s (%s)\n", output, input_dir);
        return 0;
    }

    {
        int iso_rc = armake_try_enable_packaging_fs_boundary(input_dir, input_dir, output);
        if (iso_rc != 0) {
            printf("[ERRO] Isolamento de filesystem indisponivel para pack (rc=%d)\n", iso_rc);
            return 1;
        }
    }

    zip_writer_t *z = zip_open_arapp(output);
    if (!z) {
        printf("[ERRO] Nao foi possivel criar: %s\n", output);
        return 1;
    }

    char path_buf[1024];
    walk_dir(input_dir, NULL, z, path_buf, sizeof(path_buf));

    zip_close(z);
    printf("[OK] %s criado legado (%s)\n", output, input_dir);
    return 0;
}

static int read_manifest(const char *path, ar_app_manifest_t *m) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0) { fclose(f); return -1; }
    char *json = (char *)malloc((size_t)len + 1U);
    if (!json) { fclose(f); return -1; }
    if (fread(json, 1U, (size_t)len, f) != (size_t)len) {
        fclose(f);
        free(json);
        return -1;
    }
    fclose(f);
    json[len] = '\0';

    /* skip leading whitespace and ARM header — search for opening { */
    char *data = json;
    while (data < json + len && (*data == ' ' || *data == '\t' || *data == '\n' || *data == '\r'))
        data++;
    if (json + len - data >= 17 && memcmp(data, "ALRIGROUP@APPMAKE", 17) == 0) {
        data += 17;
        while (data < json + len && *data != '{') data++;
    }

    int ret = ar_manifest_parse(data, m);
    free(json);
    return ret;
}

static int has_appmake_header(const char *path) {
    unsigned char hdr[20];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int n = (int)fread(hdr, 1, 20, f);
    fclose(f);
    for (int i = 0; i < n; i++) {
        if (hdr[i] == ' ' || hdr[i] == '\t' || hdr[i] == '\n' || hdr[i] == '\r')
            continue;
        if (i + 17 <= n && memcmp(hdr + i, "ALRIGROUP@APPMAKE", 17) == 0) return 1;
        break;
    }
    return 0;
}

static int has_ext(const char *name, const char *ext) {
    const char *e = strrchr(name, '.');
    return e && strcmp(e, ext) == 0;
}

static int find_manifest(const char *dir, char *out, int out_size) {
    /* if it's already a file, use it directly */
    FILE *test = fopen(dir, "rb");
    if (test) {
        fclose(test);
        if (has_appmake_header(dir)) {
            snprintf(out, out_size, "%s", dir);
            return 0;
        }
    }

    walker_t w;
    if (walker_open(&w, dir) != 0) return -1;

    char name[1024];
    int is_dir;

    /* 1. procurar por ALRIGROUP@APPMAKE header em qualquer arquivo */
    while (walker_next(&w, name, &is_dir)) {
        if (!is_dir) {
            char full[1024];
            snprintf(full, sizeof(full), "%s%c%s", dir, SEPARATOR, name);
            if (has_appmake_header(full)) {
                snprintf(out, out_size, "%s", full);
                walker_close(&w);
                return 0;
            }
        }
    }
    walker_close(&w);

    /* 2. procurar por *.arappmake */
    if (walker_open(&w, dir) != 0) return -1;
    while (walker_next(&w, name, &is_dir)) {
        if (!is_dir && has_ext(name, ".arappmake")) {
            snprintf(out, out_size, "%s%c%s", dir, SEPARATOR, name);
            walker_close(&w);
            return 0;
        }
    }
    walker_close(&w);

    /* 3. fallback: *.armake (legacy) */
    if (walker_open(&w, dir) != 0) return -1;
    while (walker_next(&w, name, &is_dir)) {
        if (!is_dir && has_ext(name, ".armake")) {
            snprintf(out, out_size, "%s%c%s", dir, SEPARATOR, name);
            walker_close(&w);
            return 0;
        }
    }
    walker_close(&w);

    return -1;
}

static int pack_file(zip_writer_t *z, const char *dir, const char *file) {
    char fullpath[1024];
    if (file[0] == '/') {
        /* directory entry: validate relative subpath before walking */
        if (!file[1] || validate_pack_file_path(dir, file + 1) != 0) {
            printf("[ERRO] Caminho de diretorio rejeitado por politica de isolamento: %s\n", file);
            return -1;
        }
        snprintf(fullpath, sizeof(fullpath), "%s%c%s", dir, SEPARATOR, file + 1);
        char prefix[1024];
        snprintf(prefix, sizeof(prefix), "%s", file + 1);
        walk_dir(fullpath, prefix, z, fullpath, sizeof(fullpath));
        return 0;
    }
    if (validate_pack_file_path(dir, file) != 0) {
        printf("[ERRO] Caminho de manifesto rejeitado por politica de isolamento: %s\n", file);
        return -1;
    }
    snprintf(fullpath, sizeof(fullpath), "%s%c%s", dir, SEPARATOR, file);
    FILE *f = fopen(fullpath, "rb");
    if (!f) {
        printf("[AVISO] Arquivo nao encontrado: %s\n", fullpath);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size < 0 || zip_add_entry(z, file, ZIP_METHOD_STORED) != 0 ||
        stream_file_to_zip(f, z, (size_t)size) != 0) {
        fclose(f);
        return -1;
    }
    fclose(f);
    pack_cache_busting_alias(z, fullpath, file);
    return 0;
}

static int pack_file_list(zip_writer_t *z, const char *dir,
                          char files[AR_MAX_FILES][AR_FILE_PATH_MAX],
                          int count) {
    int packed = 0;
    for (int i = 0; i < count; i++) {
        if (validate_manifest_relative_path(files[i]) != 0) {
            printf("[ERRO] Caminho de manifesto rejeitado por politica de isolamento: %s\n", files[i]);
            return -1;
        }
        if (pack_file(z, dir, files[i]) == 0) {
            packed++;
        } else {
            return -1;
        }
    }
    return packed;
}

static int is_platform(const char *target, const char *name) {
    return strcmp(target, name) == 0;
}

/* ------------------------------------------------------------------ */
/* Build steps engine                                                   */
/* ------------------------------------------------------------------ */

static int validate_build_command_security(const char *cmd) {
    if (!cmd || cmd[0] == '\0') return -1;
    for (const char *p = cmd; *p; p++) {
        if (*p == '\n' || *p == '\r' || (unsigned char)*p < 0x20) {
            return -1;
        }
    }
    return 0;
}

/* Expande variáveis simples em 'tpl' -> 'out':
   $APP_NAME, $APP_DIR, $ARCORE, $STAGING, $ARWE_BUILD
   Retorna 0 em sucesso, -1 em truncamento/argumento invalido. */
static int expand_vars(char *out, int cap,
                       const char *tpl,
                       const char *app_name,
                       const char *app_dir,
                       const char *arcore_dir,
                       const char *staging,
                       const char *arwe_build) {
    int wi = 0;
    const char *p = tpl;
    if (!out || cap <= 0 || !tpl) {
        if (out && cap > 0) out[0] = '\0';
        return -1;
    }
    while (*p) {
        if (*p != '$') {
            if (wi + 1 >= cap) { out[0] = '\0'; return -1; }
            out[wi++] = *p++;
            continue;
        }
        p++;
        const char *sub = NULL;
        if      (strncmp(p, "APP_NAME", 8) == 0) { sub = app_name;   p += 8; }
        else if (strncmp(p, "APP_DIR",  7) == 0) { sub = app_dir;    p += 7; }
        else if (strncmp(p, "ARCORE",   6) == 0) { sub = arcore_dir; p += 6; }
        else if (strncmp(p, "STAGING",  7) == 0) { sub = staging;    p += 7; }
        else if (strncmp(p, "ARWE_BUILD", 10) == 0) { sub = arwe_build; p += 10; }
        else if (strncmp(p, "ARWN_BUILD", 10) == 0) { sub = arwe_build; p += 10; }
        else {
            if (wi + 1 >= cap) { out[0] = '\0'; return -1; }
            out[wi++] = '$';
            continue;
        }
        if (sub) {
            size_t sl_u = strlen(sub);
            if (sl_u > (size_t)(cap - wi - 1)) {
                out[0] = '\0';
                return -1;
            }
            memcpy(out + wi, sub, sl_u);
            wi += (int)sl_u;
        }
    }
    out[wi] = '\0';
    return 0;
}

/* Resolve o path do binário arwe_build. Usa --arwe-build, senão
   <arcore>/.staging/arwe/arwe_build. Retorna 0 em sucesso.         */
static int resolve_arwe_build(const char *arcore_dir, const char *override,
                              char *out, int cap) {
    if (override && override[0]) {
        snprintf(out, cap, "%s", override);
        return 0;
    }
    if (arcore_dir[0]) {
#ifdef _WIN32
        snprintf(out, cap, "%s\\.staging\\arwe\\arwe_build.exe", arcore_dir);
#else
        snprintf(out, cap, "%s/.staging/arwe/arwe_build", arcore_dir);
        if (access(out, 0) != 0)
            snprintf(out, cap, "%s/.staging/arwe/arwe_build", arcore_dir);
#endif
        return 0;
    }
    return -1;
}

static int probe_arcore_candidate(const char *cand) {
    if (!cand || !cand[0]) return 0;
    const char *probes[] = {
        "armake", "armake.exe",
        "alrios", "alrios.exe",
        "arcore", "arcore.exe",
        "lib", ".staging", "registry.json", NULL
    };
    for (int i = 0; probes[i]; i++) {
        char p[1400];
        snprintf(p, sizeof(p), "%s%c%s", cand, SEPARATOR, probes[i]);
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); return 1; }
#ifndef _WIN32
        struct stat st;
        if (stat(p, &st) == 0) return 1;
#endif
    }
    return 0;
}

static int get_self_dir(char *out, int cap) {
#ifdef _WIN32
    char path[1024] = {0};
    DWORD len = GetModuleFileNameA(NULL, path, sizeof(path) - 1);
    if (len > 0) {
        char *last = strrchr(path, '\\');
        if (!last) last = strrchr(path, '/');
        if (last) {
            *last = 0;
            snprintf(out, cap, "%s", path);
            return 0;
        }
    }
#else
    char path[1024] = {0};
    ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (len > 0) {
        path[len] = 0;
        char *last = strrchr(path, '/');
        if (last) {
            *last = 0;
            snprintf(out, cap, "%s", path);
            return 0;
        }
    }
#endif
    return -1;
}

static int is_safe_app_name(const char *name) {
    if (!name || !name[0] || name[0] == '.') return 0;
    if (strstr(name, "..") != NULL) return 0;
    size_t len = 0;
    for (const char *p = name; *p; p++, len++) {
        unsigned char c = (unsigned char)*p;
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') {
            return 0;
        }
    }
    return len > 0 && len < 128;
}

/* Encodes and strictly validates paths passed into command line shells (prevents CWE-78/CWE-88) */
static int encode_shell_path(const char *in, char *out, size_t out_cap) {
    if (!in || !out || out_cap == 0) {
        if (out && out_cap > 0) out[0] = '\0';
        return -1;
    }
    size_t j = 0;
#ifdef _WIN32
    int has_space = (strchr(in, ' ') != NULL);
    for (size_t i = 0; in[i]; i++) {
        unsigned char c = (unsigned char)in[i];
        if (!isalnum(c) && c != '/' && c != '\\' && c != '.' && c != '_' && c != '-' && c != ':' && c != ' ') {
            out[0] = '\0';
            return -1;
        }
    }
    size_t in_len = strlen(in);
    if (has_space) {
        if (in_len == 0U || in[in_len - 1U] == '\\' || in_len + 3U > out_cap) {
            out[0] = '\0';
            return -1;
        }
        out[j++] = '"';
        memcpy(out + j, in, in_len);
        j += in_len;
        out[j++] = '"';
        out[j] = '\0';
        return 0;
    }
    if (in_len + 1U > out_cap) { out[0] = '\0'; return -1; }
    memcpy(out, in, in_len + 1U);
    return 0;
#else
    for (size_t i = 0; in[i]; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == ' ') {
            if (j + 2U >= out_cap) {
                out[0] = '\0';
                return -1;
            }
            out[j++] = '\\';
            out[j++] = ' ';
        } else if (isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-') {
            if (j + 1U >= out_cap) {
                out[0] = '\0';
                return -1;
            }
            out[j++] = (char)c;
        } else {
            out[0] = '\0';
            return -1;
        }
    }
    out[j] = '\0';
    return 0;
#endif
}

/* Validates that path from environment variables contains only safe filesystem characters */
static int is_safe_env_path(const char *path) {
    if (!path || !path[0]) return 0;
    if (strstr(path, "..") != NULL) return 0;
    for (const char *p = path; *p; p++) {
        unsigned char c = (unsigned char)*p;
#ifdef _WIN32
        if (!isalnum(c) && c != '/' && c != '\\' && c != '.' && c != '_' && c != '-' && c != ':' && c != ' ') {
            return 0;
        }
#else
        if (!isalnum(c) && c != '/' && c != '.' && c != '_' && c != '-' && c != ' ') {
            return 0;
        }
#endif
    }
    return 1;
}

/* Sobe dirs a partir de 'start' procurando o diretorio 'arcore/'. */
static int find_arcore_dir(const char *start, char *out, int cap) {
    const char *env = getenv("ARCORE_HOME");
    if (!env || !env[0]) env = getenv("ARCORE");
    if (env && env[0] && is_safe_env_path(env)) {
        if (probe_arcore_candidate(env)) {
            snprintf(out, cap, "%s", env);
            return 0;
        }
    }

    /* 1. Procura no diretorio do proprio binario armake */
    char self_dir[1024] = {0};
    if (get_self_dir(self_dir, sizeof(self_dir)) == 0) {
        if (probe_arcore_candidate(self_dir)) {
            snprintf(out, cap, "%s", self_dir);
            return 0;
        }
        char sub[1200];
        snprintf(sub, sizeof(sub), "%s%carcore", self_dir, SEPARATOR);
        if (probe_arcore_candidate(sub)) {
            snprintf(out, cap, "%s", sub);
            return 0;
        }
    }

    /* 2. Sobe diretorios a partir de start */
    char cur[1024];
    if (is_abs_path(start)) {
        snprintf(cur, sizeof(cur), "%s", start);
    } else {
        char cwd[1024] = {0};
#ifdef _WIN32
        if (!_getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
#else
        if (!getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
#endif
        if (cwd[0]) {
            snprintf(cur, sizeof(cur), "%s%c%s", cwd, SEPARATOR, start);
        } else {
            snprintf(cur, sizeof(cur), "%s", start);
        }
    }
    for (int depth = 0; depth < 16; depth++) {
        char candidate[1300];
        snprintf(candidate, sizeof(candidate), "%s%carcore", cur, SEPARATOR);
        if (probe_arcore_candidate(candidate)) {
            snprintf(out, cap, "%s", candidate);
            return 0;
        }
        if (probe_arcore_candidate(cur)) {
            snprintf(out, cap, "%s", cur);
            return 0;
        }
        char *last = strrchr(cur, SEPARATOR);
        if (!last || last == cur) break;
        *last = 0;
    }

    /* 3. Fallback seguro: nunca retornar vazio */
    char cwd[1024] = {0};
#ifdef _WIN32
    if (!_getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
#else
    if (!getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
#endif
    char cand[1300];
    snprintf(cand, sizeof(cand), "%s%carcore", cwd, SEPARATOR);
    if (probe_arcore_candidate(cand)) {
        snprintf(out, cap, "%s", cand);
        return 0;
    }
    snprintf(out, cap, "%s", cwd[0] ? cwd : ".");
    return 0;
}

/* Executa o pipeline de steps do manifesto. Retorna 0 em sucesso.    */
static int run_build_steps_from_manifest(ar_app_manifest_t *m,
                                         const char *app_dir,
                                         const char *staging_override,
                                         const char *arwe_build_override) {
    int has_steps  = (m->build.step_count > 0);
    int has_legacy = (m->build.command[0] != '\0');
    if (!has_steps && !has_legacy) return 0;

    if (!is_safe_app_name(m->name)) {
        printf("[ERRO] Nome de aplicativo invalido no manifesto: %s\n", m->name);
        return 1;
    }

    char arcore_dir[1024] = {0};
    find_arcore_dir(app_dir, arcore_dir, sizeof(arcore_dir));

    char arwe_build[1024] = {0};
    resolve_arwe_build(arcore_dir, arwe_build_override, arwe_build, sizeof(arwe_build));

    char safe_arcore[2048] = {0}, safe_arwe[2048] = {0};
    char safe_app[256] = {0}, safe_appdir[2048] = {0};
    if (encode_shell_path(arcore_dir, safe_arcore, sizeof(safe_arcore)) != 0 ||
        (arwe_build[0] && encode_shell_path(arwe_build, safe_arwe, sizeof(safe_arwe)) != 0) ||
        encode_shell_path(m->name, safe_app, sizeof(safe_app)) != 0 ||
        encode_shell_path(app_dir, safe_appdir, sizeof(safe_appdir)) != 0) {
        printf("[ERRO] Caminho ou nome de app com caracteres proibidos ou excedendo o limite de seguranca\n");
        return 1;
    }

    char staging_tpl[AR_BUILD_STAGING_MAX];
    if (staging_override && staging_override[0]) {
        snprintf(staging_tpl, sizeof(staging_tpl), "%s", staging_override);
    } else if (m->build.staging[0]) {
        snprintf(staging_tpl, sizeof(staging_tpl), "%s", m->build.staging);
    } else {
        snprintf(staging_tpl, sizeof(staging_tpl), "$ARCORE/.staging/$APP_NAME");
    }
    char staging[1024] = {0};
    if (expand_vars(staging, sizeof(staging), staging_tpl,
                    m->name, app_dir, arcore_dir, "", arwe_build) != 0) {
        printf("[ERRO] Caminho de staging excede o limite de buffer\n");
        return 1;
    }
    if (staging[0] == '/' && staging[1] == '.' && (staging[2] == 's' || staging[2] == '/')) {
        char fixed[1024];
        snprintf(fixed, sizeof(fixed), ".%s", staging);
        snprintf(staging, sizeof(staging), "%s", fixed);
    }

    char safe_staging[2048] = {0};
    if (staging[0] && encode_shell_path(staging, safe_staging, sizeof(safe_staging)) != 0) {
        printf("[ERRO] Caminho de staging rejeitado por politica de seguranca: %s\n", staging);
        return 1;
    }

    char saved_cwd[1024] = {0};
#ifdef _WIN32
    if (!_getcwd(saved_cwd, sizeof(saved_cwd))) saved_cwd[0] = '\0';
#else
    if (!getcwd(saved_cwd, sizeof(saved_cwd))) saved_cwd[0] = '\0';
#endif
    if (staging[0]) {
        mkdir_p(staging);
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (has_steps) {
        for (int i = 0; i < m->build.step_count; i++) {
            ar_build_step_t *step = &m->build.steps[i];
            char cmd_exp[AR_BUILD_STEP_CMD_MAX];
            if (expand_vars(cmd_exp, sizeof(cmd_exp), step->cmd,
                            safe_app, safe_appdir, safe_arcore, safe_staging, safe_arwe) != 0) {
                printf("[ERRO] step '%s': comando expandido excedeu %d bytes\n",
                       step->name[0] ? step->name : "unnamed", AR_BUILD_STEP_CMD_MAX);
                return 1;
            }
#ifdef _WIN32
            if (!strstr(cmd_exp, "-lws2_32") && (strstr(cmd_exp, "-larkernel") || strstr(cmd_exp, "-lssl") || strstr(cmd_exp, "-lcrypto") || strstr(cmd_exp, "gcc ") || strstr(cmd_exp, "cc "))) {
                size_t cur_len = strlen(cmd_exp);
                if (cur_len + sizeof(" -lws2_32") > sizeof(cmd_exp)) {
                    printf("[ERRO] step '%s': comando excedeu buffer ao adicionar -lws2_32\n",
                           step->name[0] ? step->name : "unnamed");
                    return 1;
                }
                strncat(cmd_exp, " -lws2_32", sizeof(cmd_exp) - cur_len - 1);
            }
#endif
            char step_cwd[1024];
            if (step->cwd[0]) {
                char cwd_exp[AR_BUILD_STEP_CWD_MAX];
                if (expand_vars(cwd_exp, sizeof(cwd_exp), step->cwd,
                                m->name, app_dir, arcore_dir, staging, arwe_build) != 0) {
                    printf("[ERRO] step '%s': cwd expandido excedeu limite\n",
                           step->name[0] ? step->name : "unnamed");
                    return 1;
                }
                if (snprintf(step_cwd, sizeof(step_cwd), "%s%c%s",
                             app_dir, SEPARATOR, cwd_exp) >= (int)sizeof(step_cwd)) {
                    printf("[ERRO] step '%s': caminho de cwd muito longo\n",
                           step->name[0] ? step->name : "unnamed");
                    return 1;
                }
            } else {
                snprintf(step_cwd, sizeof(step_cwd), "%s", app_dir);
            }
            printf("[BUILD] step %d/%d (%s): %s\n", i + 1, m->build.step_count,
                   step->name[0] ? step->name : "unnamed", cmd_exp);
#ifdef _WIN32
            if (_chdir(step_cwd) != 0) {
#else
            if (chdir(step_cwd) != 0) {
#endif
                printf("[ERRO] step '%s': chdir(%s) falhou\n", step->name, step_cwd);
                if (saved_cwd[0]) {
#ifdef _WIN32
                    (void)_chdir(saved_cwd);
#else
                    if (chdir(saved_cwd) != 0) {
                        fprintf(stderr, "[AVISO] nao foi possivel restaurar cwd: %s\n", saved_cwd);
                    }
#endif
                }
                return 1;
            }
            if (validate_build_command_security(cmd_exp) != 0) {
                printf("[ERRO] step '%s': comando com caracteres invalidos de controle\n", step->name);
                return 1;
            }
            int ret = safe_exec_shell(cmd_exp);
            if (saved_cwd[0]) {
#ifdef _WIN32
                (void)_chdir(saved_cwd);
#else
                if (chdir(saved_cwd) != 0) {
                    fprintf(stderr, "[AVISO] nao foi possivel restaurar cwd: %s\n", saved_cwd);
                    return 1;
                }
#endif
            }
            if (ret != 0) {
                printf("[ERRO] step '%s' falhou (exit %d)\n", step->name, ret);
                return 1;
            }
            printf("[BUILD] step '%s' OK\n", step->name[0] ? step->name : "unnamed");
        }
    } else {
        printf("[BUILD] Running: %s\n", m->build.command);
#ifdef _WIN32
        if (app_dir[0] && _chdir(app_dir) != 0) {
#else
        if (app_dir[0] && chdir(app_dir) != 0) {
#endif
            printf("[ERRO] chdir(%s) falhou\n", app_dir);
            return 1;
        }
        if (validate_build_command_security(m->build.command) != 0) {
            printf("[ERRO] comando com caracteres invalidos de controle\n");
            return 1;
        }
        int ret = safe_exec_shell(m->build.command);
        if (saved_cwd[0]) {
#ifdef _WIN32
            (void)_chdir(saved_cwd);
#else
            if (chdir(saved_cwd) != 0) {
                fprintf(stderr, "[AVISO] nao foi possivel restaurar cwd: %s\n", saved_cwd);
                return 1;
            }
#endif
        }
        if (ret != 0) { printf("[ERRO] Build command falhou (exit %d)\n", ret); return 1; }
        printf("[BUILD] OK\n");
    }

    /* Cleanup de artefatos de src/ */
    for (int i = 0; i < m->build.cleanup_count; i++) {
        char path_exp[1024];
        if (expand_vars(path_exp, sizeof(path_exp), m->build.cleanup[i],
                        m->name, app_dir, arcore_dir, staging, arwe_build) != 0) {
            continue;
        }
        char full_path[1300];
        if (path_exp[0] == '/'
#ifdef _WIN32
            || (path_exp[0] && path_exp[1] == ':')
#endif
        ) {
            snprintf(full_path, sizeof(full_path), "%s", path_exp);
        } else {
            snprintf(full_path, sizeof(full_path), "%s%c%s",
                     app_dir, SEPARATOR, path_exp);
        }
        normalize_path(full_path);
        printf("[BUILD] Removendo: %s\n", full_path);
        rm_tree(full_path);
    }

    return 0;
}

/* Copia um arquivo de origem para destino. Cria o dir pai.          */
static int copy_file_into(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return -1;
    char dirbuf[1300];
    snprintf(dirbuf, sizeof(dirbuf), "%s", dst);
    char *last = strrchr(dirbuf, SEPARATOR);
    if (last) {
        *last = '\0';
        mkdir_p(dirbuf);
        *last = SEPARATOR;
    }
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
        fwrite(buf, 1, n, out);
    fclose(out);
    fclose(in);
    return 0;
}

/* Procura um arquivo estático do manifesto no app_dir. Busca na raiz
   e em subpastas comuns (web/public, public, static).                 */
static int find_static_src(const char *app_dir, const char *file,
                           char *out, int cap) {
    static const char *subdirs[] = { "", "web/public", "public", "static", NULL };
    for (int i = 0; subdirs[i]; i++) {
        char cand[1300];
        if (subdirs[i][0])
            snprintf(cand, sizeof(cand), "%s%c%s%c%s",
                     app_dir, SEPARATOR, subdirs[i], SEPARATOR, file);
        else
            snprintf(cand, sizeof(cand), "%s%c%s", app_dir, SEPARATOR, file);
        normalize_path(cand);
        FILE *probe = fopen(cand, "rb");
        if (probe != NULL) {
            fclose(probe);
            snprintf(out, cap, "%s", cand);
            return 0;
        }
    }
    return -1;
}

/* True se o manifesto usa ARWE (build.steps referencia $ARWE_BUILD ou
   empacota config.arwe). Apps ARWE-native têm o entry = cópia de
   arwe_build; apps nativos (ex: cdn compilado por cc) não.          */
static int manifest_is_arwe(ar_app_manifest_t *m) {
    if (!m) return 0;
    for (int i = 0; i < m->build.step_count; i++) {
        if (strstr(m->build.steps[i].cmd, "ARWE_BUILD") != NULL ||
            strstr(m->build.steps[i].cmd, "ARWE_BUILD") != NULL) return 1;
    }
    for (int i = 0; i < m->file_count; i++) {
        if (strcmp(m->files[i], "config.arwe") == 0) return 1;
    }
    return 0;
}

/* Popula o staging com os arquivos estáticos do manifesto que ainda
   não existem lá (copiados do app_dir). O binário de entrada, se
   apontado via --arwe-build e o app for ARWE-native, é SEMPRE copiado
   para o staging (sempre reflete o arwe_build atual, mesmo em
   rebuilds). Apps não-ARWE (ex: cdn compilado por cc) NÃO recebem a
   cópia, preservando o binário produzido pelo build.steps.          */
static void prepare_staging(ar_app_manifest_t *m,
                            const char *app_dir,
                            const char *staging,
                            const char *arwe_build) {
    if (!staging || !staging[0]) return;
    mkdir_p(staging);

    /* 1) Copia o binário de entrada (platform entry) do arwe_build */
    if (arwe_build && arwe_build[0] && manifest_is_arwe(m)) {
        char entry[AR_ENTRY_MAX] = {0};
        char platform[32] = {0};
        ar_platform_detect(platform, sizeof(platform));
        if (ar_manifest_get_platform_entry(m, platform, entry, sizeof(entry)) != 0 && m->entry[0])
            snprintf(entry, sizeof(entry), "%s", m->entry);
        if (entry[0]) {
            char dst[1300];
            snprintf(dst, sizeof(dst), "%s%c%s", staging, SEPARATOR, entry);
            normalize_path(dst);
            if (copy_file_into(arwe_build, dst) == 0)
                printf("[STAGING] binário de entrada: %s\n", dst);
            else
                printf("[AVISO] nao foi possivel copiar %s para %s\n", arwe_build, dst);
        }
    }

    /* 2) Copia arquivos estáticos (files[]) que faltam no staging */
    for (int i = 0; i < m->file_count; i++) {
        char dst[1300];
        snprintf(dst, sizeof(dst), "%s%c%s", staging, SEPARATOR, m->files[i]);
        normalize_path(dst);
        FILE *existing = fopen(dst, "rb");
        if (existing != NULL) {
            fclose(existing);
            continue;  /* já existe no staging */
        }

        char src[1300];
        if (find_static_src(app_dir, m->files[i], src, sizeof(src)) != 0) {
            printf("[AVISO] arquivo do manifesto nao encontrado: %s\n", m->files[i]);
            continue;
        }
        if (copy_file_into(src, dst) == 0)
            printf("[STAGING] %s\n", dst);
    }
}

static unsigned long long hash_file_content(const char *path, unsigned long long seed) {
    FILE *f = fopen(path, "rb");
    if (!f) return seed;
    unsigned long long h = seed;
    unsigned char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h ^= (unsigned long long)buf[i];
            h *= 1099511628211ULL;
        }
    }
    fclose(f);
    return h;
}

static unsigned long long calc_dir_src_hash(const char *base, const char *rel, unsigned long long h) {
    walker_t w;
    if (walker_open(&w, base) != 0) return h;

    char name[1024];
    int is_dir;
    while (walker_next(&w, name, &is_dir)) {
        if (is_dir) {
            if (strcmp(name, ".git") == 0 || strcmp(name, "node_modules") == 0 ||
                strcmp(name, "build") == 0 || strcmp(name, "dist") == 0 ||
                strcmp(name, ".staging") == 0 || strcmp(name, "tmp") == 0)
                continue;
            char sub_base[1024], sub_rel[1024];
            snprintf(sub_base, sizeof(sub_base), "%s%c%s", base, SEPARATOR, name);
            if (rel && rel[0]) snprintf(sub_rel, sizeof(sub_rel), "%s/%s", rel, name);
            else snprintf(sub_rel, sizeof(sub_rel), "%s", name);
            h = calc_dir_src_hash(sub_base, sub_rel, h);
        } else {
            if (should_skip(name)) continue;
            const char *ext = strrchr(name, '.');
            if (ext && (strcmp(ext, ".hash") == 0 || strcmp(ext, ".arapp") == 0 || strcmp(ext, ".tmp") == 0))
                continue;

            char fullpath[1024];
            snprintf(fullpath, sizeof(fullpath), "%s%c%s", base, SEPARATOR, name);
            for (const char *p = name; *p; p++) {
                h ^= (unsigned long long)(*p);
                h *= 1099511628211ULL;
            }
            long sz = file_size(fullpath);
            h ^= (unsigned long long)sz;
            h *= 1099511628211ULL;
            h = hash_file_content(fullpath, h);
        }
    }
    walker_close(&w);
    return h;
}

static unsigned long long calc_app_source_hash(const char *app_dir) {
    unsigned long long h = 14695981039346656037ULL; /* FNV-1a 64-bit offset basis */
    return calc_dir_src_hash(app_dir, "", h);
}

static int cmd_build(int argc, char **argv) {

    const char *dir = ".";
    const char *output_arg = NULL;
    const char *staging_override = NULL;
    const char *arwe_build_override = NULL;
    char target[32] = {0};
    int universal = 0;
    int force_build = 0;

    /* parse flags and positional args */
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            strncpy(target, argv[++i], sizeof(target) - 1);
        } else if (strcmp(argv[i], "--universal") == 0) {
            universal = 1;
        } else if (strcmp(argv[i], "--force") == 0 || strcmp(argv[i], "-f") == 0) {
            force_build = 1;
        } else if (strcmp(argv[i], "--staging") == 0 && i + 1 < argc) {
            staging_override = argv[++i];
        } else if (strcmp(argv[i], "--arwe-build") == 0 && i + 1 < argc) {
            arwe_build_override = argv[++i];
        } else if (argv[i][0] == '-') {
            printf("[ERRO] Opcao desconhecida: %s\n", argv[i]);
            return 1;
        } else if (i == 2) {
            dir = argv[i];
        } else if (i == 3 || (!output_arg && i > 2)) {
            output_arg = argv[i];
        }
    }

    /* detect target platform if not specified */
    if (!target[0] && !universal)
        ar_platform_detect(target, sizeof(target));

    /* find manifest file */
    char manifest_path[1024] = {0};
    if (find_manifest(dir, manifest_path, sizeof(manifest_path)) != 0) {
        printf("[ERRO] Nenhum manifesto (.arappmake/.armake) encontrado em: %s\n", dir);
        return 1;
    }

    if (!manifest_path[0]) {
        printf("[ERRO] Nenhum manifesto encontrado em: %s\n", dir);
        return 1;
    }

    ar_app_manifest_t m;
    if (read_manifest(manifest_path, &m) != 0) {
        printf("[ERRO] Nao foi possivel ler: %s\n", manifest_path);
        return 1;
    }
    if (!is_safe_app_name(m.name)) {
        printf("[ERRO] Nome de aplicativo invalido no manifesto: %s\n", m.name);
        return 1;
    }
    if (m.bin[0] && validate_manifest_relative_path(m.bin) != 0) {
        printf("[ERRO] Caminho de 'bin' rejeitado no manifesto: %s\n", m.bin);
        return 1;
    }

    char app_dir_buf[1024] = {0};
    snprintf(app_dir_buf, sizeof(app_dir_buf), "%s", manifest_path);
    char *lsep = strrchr(app_dir_buf, SEPARATOR);
    if (lsep) *lsep = '\0';
    else snprintf(app_dir_buf, sizeof(app_dir_buf), "%s", dir);

    if (m.spec_version >= 3) {
        char gate_err[256] = {0};
        if (alrios_arapp_validate_layout(app_dir_buf, m.name, m.spec_version, gate_err, sizeof(gate_err)) != 0) {
            printf("[ERRO] ALRIOS v3 Gate: %s\n", gate_err[0] ? gate_err : "layout invalido");
            return 1;
        }
        if (m.file_count < 0 || m.file_count > AR_MAX_FILES) {
            printf("[ERRO] ALRIOS v3 Allowlist Gate: file_count fora do limite\n");
            return 1;
        }
        const char *file_ptrs[AR_MAX_FILES];
        size_t file_ptrs_count = 0;
        for (int fi = 0; fi < m.file_count; fi++) {
            file_ptrs[file_ptrs_count++] = m.files[fi];
        }
        if (alrios_arapp_validate_allowlist(&m, file_ptrs, file_ptrs_count, gate_err, sizeof(gate_err)) != 0) {
            printf("[ERRO] ALRIOS v3 Allowlist Gate: %s\n", gate_err[0] ? gate_err : "artefato proibido");
            return 1;
        }
    }

    /* determine output path */
    char output[1024];
    if (output_arg) {
        snprintf(output, sizeof(output), "%s", output_arg);
    } else if (m.bin[0]) {
        snprintf(output, sizeof(output), "%s%c%s", dir, SEPARATOR, m.bin);
    } else {
        snprintf(output, sizeof(output), "%s%c%s.arapp", dir, SEPARATOR, m.name);
    }
    normalize_path(output);

    /* --- Content-Hash Incremental Checking --- */
    char hash_file[1024];
    snprintf(hash_file, sizeof(hash_file), "%s.hash", output);
    unsigned long long current_src_hash = calc_app_source_hash(app_dir_buf);

    if (!force_build && file_size(output) > 0) {
        FILE *hf = fopen(hash_file, "r");
        if (hf) {
            unsigned long long cached_hash = 0;
            if (fscanf(hf, "%llx", &cached_hash) == 1 && cached_hash == current_src_hash) {
                fclose(hf);
                printf("\033[32m[armake]\033[0m \033[1m[UP-TO-DATE]\033[0m %s (source unchanged, 0.00s)\n", m.name);
                return 0;
            }
            fclose(hf);
        }
    }

    /* --- Execute build steps / legacy command if specified --- */
    int has_build = (m.build.step_count > 0 || m.build.command[0]);
    if (!has_build) {
        int iso_rc = armake_try_enable_packaging_fs_boundary(app_dir_buf, app_dir_buf, output);
        if (iso_rc != 0) {
            printf("[ERRO] Isolamento de filesystem indisponivel para empacotamento (rc=%d)\n", iso_rc);
            return 1;
        }
    }
    if (has_build) {
        set_g_appdir(app_dir_buf);
        g_snap_count = 0;
        g_snap = NULL;
        snap_dir(app_dir_buf, "", &g_snap, &g_snap_count);

        if (run_build_steps_from_manifest(&m, app_dir_buf, staging_override, arwe_build_override) != 0) {
            cleanup_and_report();
            return 1;
        }
    }

    /* create output directory if needed */
    char *last_sep = strrchr(output, SEPARATOR);
    if (last_sep) {
        *last_sep = '\0';
        mkdir_p(output);
        *last_sep = SEPARATOR;
    }

    zip_writer_t *z = zip_open_arapp(output);
    if (!z) {
        printf("[ERRO] Nao foi possivel criar: %s\n", output);
        cleanup_and_report();
        return 1;
    }

    /* always include the manifest with APPMAKE header */
    {
        FILE *af = fopen(manifest_path, "rb");
        if (af) {
            fseek(af, 0, SEEK_END);
            long alen = ftell(af);
            fseek(af, 0, SEEK_SET);
            unsigned char *arm_content = (unsigned char *)malloc((size_t)alen + 1);
            if (!arm_content) {
                fclose(af);
                zip_close(z);
                cleanup_and_report();
                return 1;
            }
            size_t read_bytes = fread(arm_content, 1, (size_t)alen, af);
            fclose(af);
            if (read_bytes != (size_t)alen) {
                free(arm_content);
                zip_close(z);
                cleanup_and_report();
                return 1;
            }
            arm_content[alen] = '\0';

            unsigned char *json_data = arm_content;
            while ((long)(json_data - arm_content) < alen &&
                   (*json_data == ' ' || *json_data == '\t' || *json_data == '\n' || *json_data == '\r'))
                json_data++;
            int has_header = ((long)(alen - (json_data - arm_content)) >= 17 &&
                              memcmp(json_data, "ALRIGROUP@APPMAKE", 17) == 0);
            if (has_header) {
                json_data += 17;
                while ((long)(json_data - arm_content) < alen && *json_data != '{')
                    json_data++;
            }
            long json_len = (long)(alen - (json_data - arm_content));
            if (json_len < 0) json_len = 0;

            const char *manifest_name = strrchr(manifest_path, SEPARATOR);
            if (!manifest_name) manifest_name = manifest_path; else manifest_name++;

            zip_add_entry(z, manifest_name, ZIP_METHOD_STORED);
            unsigned char arm_hdr[20];
            memset(arm_hdr, 0, 20);
            memcpy(arm_hdr, "ALRIGROUP@APPMAKE", 17);
            ar_write_le16(arm_hdr + 18, 0x0001);
            zip_write(z, arm_hdr, 20);
            zip_write(z, json_data, (int)json_len);

            free(arm_content);
        }
    }

    int total_packed = 0;
    int pack_failed = 0;

    if (has_build && m.file_count > 0) {
        /* Resolve staging e tenta empacotar de lá; fallback = dir do manifesto */
        char app_dir_buf2[1024] = {0};
        snprintf(app_dir_buf2, sizeof(app_dir_buf2), "%s", manifest_path);
        char *lsep2 = strrchr(app_dir_buf2, SEPARATOR);
        if (lsep2) *lsep2 = '\0';
        else snprintf(app_dir_buf2, sizeof(app_dir_buf2), "%s", dir);

        char arcore_buf[1024] = {0};
        find_arcore_dir(app_dir_buf2, arcore_buf, sizeof(arcore_buf));

        char arwe_build_buf[1024] = {0};
        resolve_arwe_build(arcore_buf, arwe_build_override, arwe_build_buf, sizeof(arwe_build_buf));

        char stg_tpl[AR_BUILD_STAGING_MAX];
        if (staging_override && staging_override[0])
            snprintf(stg_tpl, sizeof(stg_tpl), "%s", staging_override);
        else if (m.build.staging[0])
            snprintf(stg_tpl, sizeof(stg_tpl), "%s", m.build.staging);
        else
            snprintf(stg_tpl, sizeof(stg_tpl), "$ARCORE/.staging/$APP_NAME");
        char staging_resolved[1024] = {0};
        if (expand_vars(staging_resolved, sizeof(staging_resolved), stg_tpl,
                        m.name, app_dir_buf2, arcore_buf, "", arwe_build_buf) != 0) {
            printf("[ERRO] Caminho de staging excedeu o limite de buffer\n");
            pack_failed = 1;
            staging_resolved[0] = '\0';
        }

        if (!pack_failed) {
            /* Prepara o staging com o binário de entrada + arquivos estáticos */
            prepare_staging(&m, app_dir_buf2, staging_resolved, arwe_build_buf);

            /* Verifica se o primeiro file do manifesto existe no staging */
            int staging_ok = 0;
            if (staging_resolved[0]) {
                char probe[1300];
                snprintf(probe, sizeof(probe), "%s%c%s",
                         staging_resolved, SEPARATOR, m.files[0]);
                FILE *pf = fopen(probe, "rb");
                if (pf) { fclose(pf); staging_ok = 1; }
            }

            const char *pack_dir = staging_ok ? staging_resolved : app_dir_buf2;
            printf("[INFO] Empacotando de: %s\n", pack_dir);
            int packed_now = pack_file_list(z, pack_dir, m.files, m.file_count);
            if (packed_now < 0) pack_failed = 1;
            else total_packed += packed_now;
        }
    } else if (has_build) {
        /* build.command legado sem files[]: pack dir inteiro */
        char path_buf[1024];
        walk_dir(dir, NULL, z, path_buf, sizeof(path_buf));
        total_packed = 1;
    } else {
        /* Sem build: pack normal via platform entry + files[] */
        {
            char platform_entry[AR_ENTRY_MAX] = {0};
            int is_win = !universal && is_platform(target, "windows");
            int is_lin = !universal && !is_win;

            if (is_win)
                ar_manifest_get_platform_entry(&m, "windows", platform_entry, sizeof(platform_entry));
            else if (is_lin)
                ar_manifest_get_platform_entry(&m, "linux", platform_entry, sizeof(platform_entry));

            if (!platform_entry[0] && m.entry[0])
                snprintf(platform_entry, sizeof(platform_entry), "%s", m.entry);

            if (platform_entry[0]) {
                if (pack_file(z, dir, platform_entry) == 0)
                    total_packed++;
                else
                    pack_failed = 1;
            }

            if (universal) {
                char win_entry[AR_ENTRY_MAX] = {0}, lin_entry[AR_ENTRY_MAX] = {0};
                ar_manifest_get_platform_entry(&m, "windows", win_entry, sizeof(win_entry));
                ar_manifest_get_platform_entry(&m, "linux", lin_entry, sizeof(lin_entry));
                if (win_entry[0]) {
                    if (pack_file(z, dir, win_entry) == 0) total_packed++;
                    else pack_failed = 1;
                }
                if (lin_entry[0] && strcmp(lin_entry, win_entry) != 0) {
                    if (pack_file(z, dir, lin_entry) == 0) total_packed++;
                    else pack_failed = 1;
                }
            }
        }

        /* pack common files */
        {
            int packed_now = pack_file_list(z, dir, m.files, m.file_count);
            if (packed_now < 0) pack_failed = 1;
            else total_packed += packed_now;
        }

        /* pack platform-specific files */
        if (universal) {
            int packed_win = pack_file_list(z, dir, m.files_windows, m.files_windows_count);
            int packed_lin = pack_file_list(z, dir, m.files_linux, m.files_linux_count);
            if (packed_win < 0 || packed_lin < 0) pack_failed = 1;
            else total_packed += packed_win + packed_lin;
            printf("[INFO] Alvo: universal (windows + linux)\n");
        } else {
            int is_win = is_platform(target, "windows");
            int packed_now;
            if (is_win) {
                packed_now = pack_file_list(z, dir, m.files_windows, m.files_windows_count);
                printf("[INFO] Alvo: windows\n");
            } else {
                packed_now = pack_file_list(z, dir, m.files_linux, m.files_linux_count);
                printf("[INFO] Alvo: %s\n", target);
            }
            if (packed_now < 0) pack_failed = 1;
            else total_packed += packed_now;
        }
    }

    if (pack_failed) {
        zip_close(z);
        cleanup_and_report();
        remove_file_(output);
        return 1;
    }

    zip_close(z);
    cleanup_and_report();

    FILE *hf = fopen(hash_file, "w");
    if (hf) {
        fprintf(hf, "%llx\n", current_src_hash);
        fclose(hf);
    }

    printf("[OK] %s criado (%d files)\n", output, total_packed);
    return 0;
}

static int parse_u64_decimal(const char *text, uint64_t *out_value) {
    char *end = NULL;
    unsigned long long value;

    if (!text || !out_value || text[0] == '\0' || text[0] == '-') {
        return -1;
    }
    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno == ERANGE || !end || *end != '\0') {
        return -1;
    }
    *out_value = (uint64_t)value;
    return 0;
}

static int parse_v2_architecture(const char *name, uint16_t *out_architecture) {
    if (!name || !out_architecture) return -1;
    if (strcmp(name, "x86_64") == 0 || strcmp(name, "amd64") == 0) {
        *out_architecture = ALRIOS_ARAPP_V2_ARCH_X86_64;
        return 0;
    }
    if (strcmp(name, "aarch64") == 0 || strcmp(name, "arm64") == 0) {
        *out_architecture = ALRIOS_ARAPP_V2_ARCH_AARCH64;
        return 0;
    }
    if (strcmp(name, "riscv64") == 0) {
        *out_architecture = ALRIOS_ARAPP_V2_ARCH_RISCV64;
        return 0;
    }
    return -1;
}

static int parse_v2_profile(const char *name, uint32_t *out_profile_flag) {
    if (!name || !out_profile_flag) return -1;
    if (strcmp(name, "enterprise") == 0) {
        *out_profile_flag = ALRIOS_ARAPP_V2_FLAG_PROFILE_ENTERPRISE;
        return 0;
    }
    if (strcmp(name, "performance") == 0) {
        *out_profile_flag = ALRIOS_ARAPP_V2_FLAG_PROFILE_PERFORMANCE;
        return 0;
    }
    return -1;
}

static int set_v2_option_once(const char **slot, const char *value) {
    if (!slot || !value || *slot) return -1;
    *slot = value;
    return 0;
}

static int cmd_package_v2(int argc, char **argv) {
    const char *manifest = NULL;
    const char *payload = NULL;
    const char *output = NULL;
    const char *arch_name = "x86_64";
    const char *profile_name = "enterprise";
    alrios_armake_v2_options_t options;
    int index;
    int status;

    memset(&options, 0, sizeof(options));
    options.issued_at = ALRIOS_ARMAKE_V2_DEFAULT_ISSUED_AT;
    options.expires_at = ALRIOS_ARMAKE_V2_DEFAULT_EXPIRES_AT;

    for (index = 2; index < argc; ++index) {
        if (strcmp(argv[index], "--manifest") == 0 && index + 1 < argc) {
            if (set_v2_option_once(&manifest, argv[++index]) != 0) goto invalid;
        } else if (strcmp(argv[index], "--payload") == 0 && index + 1 < argc) {
            if (set_v2_option_once(&payload, argv[++index]) != 0) goto invalid;
        } else if (strcmp(argv[index], "--out") == 0 && index + 1 < argc) {
            if (set_v2_option_once(&output, argv[++index]) != 0) goto invalid;
        } else if (strcmp(argv[index], "--arch") == 0 && index + 1 < argc) {
            arch_name = argv[++index];
        } else if (strcmp(argv[index], "--profile") == 0 && index + 1 < argc) {
            profile_name = argv[++index];
        } else if (strcmp(argv[index], "--issued-at") == 0 && index + 1 < argc) {
            if (parse_u64_decimal(argv[++index], &options.issued_at) != 0) goto invalid;
        } else if (strcmp(argv[index], "--expires-at") == 0 && index + 1 < argc) {
            if (parse_u64_decimal(argv[++index], &options.expires_at) != 0) goto invalid;
        } else {
            goto invalid;
        }
    }
    if (!manifest || !payload || !output ||
        parse_v2_architecture(arch_name, &options.target_arch) != 0 ||
        parse_v2_profile(profile_name, &options.container_flags) != 0) {
        goto invalid;
    }
    options.container_flags |= ALRIOS_ARAPP_V2_FLAG_RING_DEVMODE;

    status = alrios_armake_package_v2(manifest, payload, output, &options);
    if (status != ALRIOS_ARMAKE_V2_OK) {
        fprintf(stderr, "[ERRO] package-v2: %s (rc=%d)\n",
                alrios_armake_v2_error_string(status), status);
        return 1;
    }
    printf("[OK] envelope .arapp v2 unsigned criado: %s\n", output);
    return 0;

invalid:
    fprintf(stderr, "[ERRO] argumentos invalidos para package-v2\n");
    print_usage();
    return 1;
}

static int cmd_index(int argc, char **argv) {
    const char *dir_path = NULL;
    const char *out_path = NULL;
    const char *key_path = NULL;
    uint8_t private_key[ALRIOS_PACKAGE_INDEX_ED25519_PRIVATE_KEY_SIZE];
    int status;
    int i;

    for (i = 2; i < argc; ++i) {
        if ((strcmp(argv[i], "--dir") == 0 || strcmp(argv[i], "-d") == 0) && i + 1 < argc) {
            dir_path = argv[++i];
        } else if ((strcmp(argv[i], "--out") == 0 || strcmp(argv[i], "-o") == 0) && i + 1 < argc) {
            out_path = argv[++i];
        } else if ((strcmp(argv[i], "--key") == 0 || strcmp(argv[i], "--private-key") == 0 ||
                    strcmp(argv[i], "--key-file") == 0 || strcmp(argv[i], "-k") == 0) && i + 1 < argc) {
            key_path = argv[++i];
        } else {
            fprintf(stderr, "[ERRO] argumento desconhecido para index: %s\n", argv[i]);
            print_usage();
            return 1;
        }
    }

    if (!dir_path || !out_path || !key_path) {
        fprintf(stderr, "[ERRO] index exige --dir, --out e --key\n");
        print_usage();
        return 1;
    }

    status = alrios_package_index_load_private_key_file(key_path, private_key);
    if (status != ALRIOS_PACKAGE_INDEX_OK) {
        fprintf(stderr, "[ERRO] falha ao carregar chave privada Ed25519 de %s: %s (rc=%d)\n",
                key_path, alrios_package_index_error_string(status), status);
        return 1;
    }

    status = alrios_package_index_write_directory(dir_path, out_path, private_key);
    memset(private_key, 0, sizeof(private_key));
    if (status != ALRIOS_PACKAGE_INDEX_OK) {
        fprintf(stderr, "[ERRO] falha ao gerar index: %s (rc=%d)\n",
                alrios_package_index_error_string(status), status);
        return 1;
    }

    printf("[OK] manifest index assinado gerado em: %s\n", out_path);
    return 0;
}

static int cmd_extract(int argc, char **argv) {
    if (argc < 4) { print_usage(); return 1; }
    const char *archive = argv[2];
    const char *outdir = argv[3];
    const char *passphrase = NULL;

    for (int i = 4; i < argc; i++) {
        if ((strcmp(argv[i], "--passphrase") == 0 || strcmp(argv[i], "-p") == 0) && i + 1 < argc) {
            passphrase = argv[++i];
        }
    }

    if (arpkg_is_arpkg(archive)) {
        int rc = arpkg_unpack(archive, outdir, passphrase);
        if (rc == 0) {
            printf("[OK] Extraido com sucesso (ARPKG v3 proprietario): %s -> %s\n", archive, outdir);
            return 0;
        } else if (rc == -2) {
            printf("[ERRO] Pacote cifrado (ARPKG v3 ENCRYPTED). Informe a senha com --passphrase <senha>\n");
            return 1;
        } else if (rc == -3) {
            printf("[ERRO] Falha de autenticacao criptografica (senha incorreta ou pacote adulterado)\n");
            return 1;
        } else if (rc == -4) {
            printf("[SECURITY ALERT] Pacote rejeitado: tentativa de Path Traversal (ARPKG-Slip / CWE-22) detectada!\n");
            return 1;
        } else if (rc == -5) {
            printf("[SECURITY ALERT] Pacote rejeitado: limite de seguranca violado (Decompression/Memory Bomb / CWE-400)!\n");
            return 1;
        }
        printf("[ERRO] Falha ao extrair pacote ARPKG v3 (rc=%d)\n", rc);
        return 1;
    }

    zip_reader_t *z = zip_reader_open(archive);
    if (!z) {
        printf("[ERRO] Nao foi possivel abrir: %s\n", archive);
        return 1;
    }

    int count = zip_reader_count(z);
    for (int i = 0; i < count; i++) {
        int ret = zip_reader_extract(z, i, outdir);
        if (ret == 0) {
            zip_entry_t e;
            zip_reader_entry(z, i, &e);
            printf("  extraido: %s\n", e.name);
        } else if (ret == -2) {
            printf("  ignorado (compressao nao suportada): entry %d\n", i);
        }
    }

    zip_reader_close(z);
    printf("[OK] Extraido para: %s\n", outdir);
    return 0;
}

static int cmd_list(int argc, char **argv) {
    if (argc < 3) { print_usage(); return 1; }
    const char *archive = argv[2];

    zip_reader_t *z = zip_reader_open(archive);
    if (!z) {
        printf("[ERRO] Nao foi possivel abrir: %s\n", archive);
        return 1;
    }

    int count = zip_reader_count(z);
    printf("Arquivo: %s (%d entries)\n", archive, count);
    printf("----------------------------------------\n");
    for (int i = 0; i < count; i++) {
        zip_entry_t e;
        if (zip_reader_entry(z, i, &e) == 0) {
            int is_dir = (e.name[strlen(e.name)-1] == '/');
            printf("  %c  %s\n", is_dir ? 'D' : ' ', e.name);
        }
    }
    printf("----------------------------------------\n");

    zip_reader_close(z);
    return 0;
}

static int cmd_header(int argc, char **argv) {
    if (argc < 3) { print_usage(); return 1; }
    const char *path = argv[2];
    if (ar_write_header_file(path) != 0) {
        printf("[ERRO] Nao foi possivel escrever header em: %s\n", path);
        return 1;
    }
    printf("[OK] Header ALRIGROUP@APP gravado em: %s\n", path);
    return 0;
}

/* Directory containing the armake executable (base do arcore em producao) */
static void get_exe_dir(char *buf, int size) {
#ifdef _WIN32
    GetModuleFileNameA(NULL, buf, size);
#else
    ssize_t n = readlink("/proc/self/exe", buf, size - 1);
    if (n > 0) {
        buf[n] = '\0';
    } else {
        buf[0] = '\0';
        return;
    }
#endif
    char *sep = strrchr(buf, SEPARATOR);
    if (sep) *sep = '\0';
}

/* armake buildapp -s <SRC> -o <OUT>
   -o apps            => <exedir>/apps/<name>.arapp
   -o <dir>           => <dir>/<name>.arapp
   -o <file.arapp>    => <file.arapp> direto */
static int cmd_buildapp(int argc, char **argv) {
    const char *src = NULL;
    const char *out = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            src = argv[++i];
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out = argv[++i];
        } else if (argv[i][0] == '-') {
            printf("[ERRO] Opcao desconhecida: %s\n", argv[i]);
            return 1;
        } else {
            printf("[ERRO] buildapp nao aceita argumentos posicionais: %s\n", argv[i]);
            return 1;
        }
    }

    if (!src) { printf("[ERRO] buildapp requer -s <SRC>\n"); return 1; }
    if (!out) { printf("[ERRO] buildapp requer -o <OUT>\n"); return 1; }

    char manifest_path[1024] = {0};
    if (find_manifest(src, manifest_path, sizeof(manifest_path)) != 0) {
        printf("[ERRO] Nenhum manifesto (.arappmake/.armake) encontrado em: %s\n", src);
        return 1;
    }

    ar_app_manifest_t m;
    if (read_manifest(manifest_path, &m) != 0) {
        printf("[ERRO] Nao foi possivel ler: %s\n", manifest_path);
        return 1;
    }
    if (!is_safe_app_name(m.name)) {
        printf("[ERRO] Nome de aplicativo invalido no manifesto: %s\n", m.name);
        return 1;
    }
    if (m.bin[0] && validate_manifest_relative_path(m.bin) != 0) {
        printf("[ERRO] Caminho de 'bin' rejeitado no manifesto: %s\n", m.bin);
        return 1;
    }

    char final_out[1024];
    char app_bin_name[256];
    if (m.bin[0]) {
        strncpy(app_bin_name, m.bin, sizeof(app_bin_name) - 1);
        app_bin_name[sizeof(app_bin_name) - 1] = '\0';
        char *dot = strrchr(app_bin_name, '.');
        if (dot && strcmp(dot, ".arapp") == 0) *dot = '\0';
    } else {
        strncpy(app_bin_name, m.name, sizeof(app_bin_name) - 1);
        app_bin_name[sizeof(app_bin_name) - 1] = '\0';
    }

    if (strcmp(out, "apps") == 0) {
        char exedir[1024];
        get_exe_dir(exedir, sizeof(exedir));
        snprintf(final_out, sizeof(final_out), "%s%capps%c%s.arapp",
                 exedir, SEPARATOR, SEPARATOR, app_bin_name);
    } else {
        const char *ext = strrchr(out, '.');
        if (ext && strcmp(ext, ".arapp") == 0) {
            snprintf(final_out, sizeof(final_out), "%s", out);
        } else {
            snprintf(final_out, sizeof(final_out), "%s%c%s.arapp",
                     out, SEPARATOR, app_bin_name);
        }
    }
    normalize_path(final_out);

    char parent[1024];
    strncpy(parent, final_out, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = '\0';
    char *last_sep = strrchr(parent, SEPARATOR);
    if (last_sep) {
        *last_sep = '\0';
        mkdir_p(parent);
        *last_sep = SEPARATOR;
    }

    printf("[BUILDAPP] %s -> %s\n", src, final_out);
    char *new_argv[5] = { argv[0], "build", (char *)src, final_out, NULL };
    return cmd_build(4, new_argv);
}

static int dispatch_legacy_command(int argc, char **argv) {
    if (argc < 2) {
        char *fake[] = { argv[0], "build", NULL };
        return cmd_build(2, fake);
    }
    if (strcmp(argv[1], "--target") == 0) {
        char *new_argv[5] = { argv[0], "build", "--target",
                              argc > 2 ? argv[2] : "windows", NULL };
        int new_argc = (argc > 2 && argv[2][0] != '-') ? 4 : 3;
        return cmd_build(new_argc, new_argv);
    }
    if (strcmp(argv[1], "build") == 0)
        return cmd_build(argc, argv);
    if (strcmp(argv[1], "buildapp") == 0)
        return cmd_buildapp(argc, argv);
    if (strcmp(argv[1], "snapshot") == 0)
        return cmd_snapshot(argc, argv);
    if (strcmp(argv[1], "cleanup") == 0)
        return cmd_cleanup(argc, argv);
    if (strcmp(argv[1], "pack") == 0)
        return cmd_pack(argc, argv);
    if (strcmp(argv[1], "extract") == 0)
        return cmd_extract(argc, argv);
    if (strcmp(argv[1], "list") == 0)
        return cmd_list(argc, argv);
    if (strcmp(argv[1], "header") == 0)
        return cmd_header(argc, argv);
    if (strcmp(argv[1], "index") == 0 || strcmp(argv[1], "package-index") == 0)
        return cmd_index(argc, argv);
    print_usage();
    return 1;
}

int alrios_armake_main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "package-v2") == 0) {
        return cmd_package_v2(argc, argv);
    }
    if (argc >= 2 && (strcmp(argv[1], "index") == 0 || strcmp(argv[1], "package-index") == 0)) {
        return cmd_index(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "--legacy") == 0) {
        char **legacy_argv = argv + 1;
        legacy_argv[0] = argv[0];
        return dispatch_legacy_command(argc - 1, legacy_argv);
    }
    if (argc >= 2 && strcmp(argv[1], "--help") == 0) {
        print_usage();
        return 0;
    }
    /* Backward compatibility: dispatch legacy commands directly */
    return dispatch_legacy_command(argc, argv);
}
