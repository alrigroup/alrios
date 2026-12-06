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

#include "alrios/platform/aros_hal.h"
#include "alrios/sandbox_defs.h"
#include "alrios/sandbox/mounts.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/landlock.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef LANDLOCK_CREATE_RULESET_VERSION
#define LANDLOCK_CREATE_RULESET_VERSION (1U << 0)
#endif

static int kernel_supports_landlock(void) {
#ifdef SYS_landlock_create_ruleset
    long abi = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    return (abi >= 1) ? 1 : 0;
#else
    return 0;
#endif
}

static void test_uid_gid_determinism(void) {
    uint32_t u1 = 0, g1 = 0;
    uint32_t u1_repeat = 0, g1_repeat = 0;
    uint32_t u2 = 0, g2 = 0;
    uint32_t u3 = 0, g3 = 0;
    uint32_t u4 = 0, g4 = 0;

    assert(alrios_sandbox_derive_app_id_ugid("com.alrios.alpha", &u1, &g1) == 0);
    assert(alrios_sandbox_derive_app_id_ugid("com.alrios.alpha", &u1_repeat, &g1_repeat) == 0);
    assert(u1 == u1_repeat);
    assert(g1 == g1_repeat);
    assert(u1 == g1);
    assert(u1 >= ALRIOS_APP_UID_MIN && u1 <= ALRIOS_APP_UID_MAX);

    assert(alrios_sandbox_derive_app_id_ugid("com.alrios.beta", &u2, &g2) == 0);
    assert(u2 >= ALRIOS_APP_UID_MIN && u2 <= ALRIOS_APP_UID_MAX);
    assert(u2 == g2);
    assert(u1 != u2);

    assert(alrios_sandbox_derive_app_id_ugid("worker-01", &u3, &g3) == 0);
    assert(alrios_sandbox_derive_app_id_ugid("worker-02", &u4, &g4) == 0);
    assert(u3 >= ALRIOS_APP_UID_MIN && u3 <= ALRIOS_APP_UID_MAX);
    assert(u4 >= ALRIOS_APP_UID_MIN && u4 <= ALRIOS_APP_UID_MAX);
    assert(u3 != u4);

    /* Fail-closed on invalid app_id inputs */
    assert(alrios_sandbox_derive_app_id_ugid(NULL, &u1, &g1) == -1);
    assert(u1 == 0U && g1 == 0U);
    assert(alrios_sandbox_derive_app_id_ugid("", &u1, &g1) == -1);
    assert(alrios_sandbox_derive_app_id_ugid("../escape", &u1, &g1) == -1);
    assert(alrios_sandbox_derive_app_id_ugid("bad/app", &u1, &g1) == -1);
    assert(alrios_sandbox_derive_app_id_ugid("bad app", &u1, &g1) == -1);
    assert(alrios_sandbox_derive_app_id_ugid("valid", NULL, &g1) == -1);
    assert(alrios_sandbox_derive_app_id_ugid("valid", &u1, NULL) == -1);

    printf("[PASS] test_uid_gid_determinism\n");
}

static void test_child_seccomp_ptrace_blocked(void) {
    pid_t pid = fork();
    assert(pid >= 0);

    if (pid == 0) {
        if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) {
            _exit(10);
        }
        if (prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) != 0) {
            _exit(11);
        }
        if (alrios_sandbox_apply_seccomp() != ALRIOS_SANDBOX_OK) {
            _exit(12);
        }
        if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) {
            _exit(13);
        }

        errno = 0;
        long rc = ptrace(PTRACE_TRACEME, 0, NULL, NULL);
        if (rc == 0) {
            _exit(14);
        }
        if (errno == EPERM || errno == ENOSYS) {
            _exit(0);
        }
        _exit(15);
    }

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    if (WIFSIGNALED(status)) {
        assert(WTERMSIG(status) == SIGSYS);
    } else {
        assert(WIFEXITED(status));
        assert(WEXITSTATUS(status) == 0);
    }

    printf("[PASS] test_child_seccomp_ptrace_blocked\n");
}

static void test_child_seccomp_unshare_blocked(void) {
    pid_t pid = fork();
    assert(pid >= 0);

    if (pid == 0) {
        if (alrios_sandbox_apply_seccomp() != ALRIOS_SANDBOX_OK) {
            _exit(20);
        }
        errno = 0;
        if (unshare(CLONE_NEWUSER) == 0) {
            _exit(21);
        }
        if (errno == EPERM || errno == ENOSYS) {
            _exit(0);
        }
        _exit(22);
    }

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    if (WIFSIGNALED(status)) {
        assert(WTERMSIG(status) == SIGSYS);
    } else {
        assert(WIFEXITED(status));
        assert(WEXITSTATUS(status) == 0);
    }

    printf("[PASS] test_child_seccomp_unshare_blocked\n");
}

static void test_child_landlock_isolation(void) {
    char base_tmpl[] = "alrios_test_ll_XXXXXX";
    char *base_dir = mkdtemp(base_tmpl);
    assert(base_dir != NULL);

    char rx_dir[512];
    char rw_dir[512];
    char forbidden_dir[512];
    char forbidden_file[512];
    char rw_script[512];

    assert(snprintf(rx_dir, sizeof(rx_dir), "%s/rx", base_dir) > 0);
    assert(snprintf(rw_dir, sizeof(rw_dir), "%s/rw", base_dir) > 0);
    assert(snprintf(forbidden_dir, sizeof(forbidden_dir), "%s/forbidden", base_dir) > 0);
    assert(snprintf(forbidden_file, sizeof(forbidden_file), "%s/secret.txt", forbidden_dir) > 0);
    assert(snprintf(rw_script, sizeof(rw_script), "%s/payload.sh", rw_dir) > 0);

    assert(mkdir(rx_dir, 0755) == 0);
    assert(mkdir(rw_dir, 0755) == 0);
    assert(mkdir(forbidden_dir, 0755) == 0);

    int sfd = open(forbidden_file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    assert(sfd >= 0);
    assert(write(sfd, "TOP_SECRET\n", 11) == 11);
    (void)close(sfd);

    int pfd = open(rw_script, O_CREAT | O_WRONLY | O_TRUNC, 0755);
    assert(pfd >= 0);
    assert(write(pfd, "#!/bin/sh\necho pwn\n", 19) == 19);
    (void)close(pfd);

    int has_ll = kernel_supports_landlock();

    pid_t pid = fork();
    assert(pid >= 0);

    if (pid == 0) {
        const char *rx_roots[] = { rx_dir };
        const char *rw_roots[] = { rw_dir };

        if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) {
            _exit(30);
        }
        if (ar_fs_restrict_app(rx_roots, 1U, rw_roots, 1U, 0) != 0) {
            _exit(31);
        }
        if (alrios_sandbox_apply_seccomp() != ALRIOS_SANDBOX_OK) {
            _exit(32);
        }

        /* 1. R/W in data_dir must succeed */
        char allowed_file[1024];
        if (snprintf(allowed_file, sizeof(allowed_file), "%s/ok.txt", rw_dir) < 0) {
            _exit(33);
        }
        int afd = open(allowed_file, O_CREAT | O_RDWR | O_TRUNC, 0644);
        if (afd < 0) {
            _exit(34);
        }
        if (write(afd, "ok", 2) != 2) {
            (void)close(afd);
            _exit(35);
        }
        (void)close(afd);

        if (has_ll) {
            /* 2. Access outside Landlock roots must fail with EACCES/EPERM */
            errno = 0;
            int ffd = open(forbidden_file, O_RDONLY);
            if (ffd >= 0) {
                (void)close(ffd);
                _exit(36);
            }
            if (errno != EACCES && errno != EPERM) {
                _exit(37);
            }

            /* 3. Execution inside rw_dir (noexec) must fail with EACCES/EPERM */
            char *const payload_argv[] = { rw_script, NULL };
            char *const empty_env[] = { NULL };
            errno = 0;
            execve(rw_script, payload_argv, empty_env);
            if (errno != EACCES && errno != EPERM) {
                _exit(38);
            }

            /* 4. Compiler execution must fail with EACCES/EPERM */
            if (access("/usr/bin/gcc", F_OK) == 0) {
                char *const gcc_argv[] = { (char *)"/usr/bin/gcc", (char *)"--version", NULL };
                errno = 0;
                execve("/usr/bin/gcc", gcc_argv, empty_env);
                if (errno != EACCES && errno != EPERM) {
                    _exit(39);
                }
            }
        }

        _exit(0);
    }

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == 0);

    /* Cleanup temp directory */
    char allowed_file[1024];
    (void)snprintf(allowed_file, sizeof(allowed_file), "%s/ok.txt", rw_dir);
    (void)unlink(allowed_file);
    (void)unlink(rw_script);
    (void)unlink(forbidden_file);
    (void)rmdir(forbidden_dir);
    (void)rmdir(rw_dir);
    (void)rmdir(rx_dir);
    (void)rmdir(base_dir);

    printf("[PASS] test_child_landlock_isolation (landlock=%s)\n", has_ll ? "enabled" : "unsupported");
}

static void test_proc_hidepid_helper(void) {
    int rc = alrios_sandbox_verify_proc_hidepid();
    assert(rc == 0 || rc == 1);
    printf("[PASS] test_proc_hidepid_helper (hidepid2=%s)\n", rc == 1 ? "active" : "inactive");
}

static void test_spawn_isolated_end_to_end(void) {
    const char *rx_candidates[] = {
        "/bin", "/usr/bin", "/lib", "/lib64", "/usr/lib", "/usr/lib64", "/etc/ld.so.cache"
    };
    const char *rx_roots[7];
    size_t rx_count = 0U;
    for (size_t i = 0U; i < sizeof(rx_candidates) / sizeof(rx_candidates[0]); ++i) {
        if (access(rx_candidates[i], F_OK) == 0) {
            rx_roots[rx_count++] = rx_candidates[i];
        }
    }

    uint32_t uid = 0U, gid = 0U;
    assert(alrios_sandbox_derive_app_id_ugid("com.alrios.e2e", &uid, &gid) == 0);

    ar_process_isolation_opts_t iso;
    memset(&iso, 0, sizeof(iso));
    iso.struct_version = AR_PROCESS_ISOLATION_ABI_VERSION;
    iso.struct_size = (uint32_t)sizeof(iso);
    iso.uid = (unsigned long)uid;
    iso.gid = (unsigned long)gid;
    iso.landlock_rx_roots = rx_roots;
    iso.landlock_rx_count = rx_count;
    iso.landlock_rw_roots = NULL;
    iso.landlock_rw_count = 0U;
    iso.require_landlock = 0;
    iso.enable_seccomp = 1;
    iso.drop_privileges_if_root = 1;
    iso.apply_seccomp_fn = alrios_sandbox_apply_seccomp;

    const char *true_bin = (access("/bin/true", X_OK) == 0) ? "/bin/true" : "/usr/bin/true";
    char *argv[] = { (char *)true_bin, NULL };
    int pid = ar_process_spawn_isolated(true_bin, argv, NULL, NULL,
                                        AR_PROCESS_FLAG_NO_DUMPABLE |
                                        AR_PROCESS_FLAG_NO_NEW_PRIVS |
                                        AR_PROCESS_FLAG_CLOSE_EXTRA_FDS,
                                        -1, -1, &iso);
    assert(pid > 0);
    assert(ar_process_wait(pid) == 0);

    printf("[PASS] test_spawn_isolated_end_to_end\n");
}

static void test_spawn_isolated_rejects_truncated_uid(void) {
    const char *true_bin = (access("/bin/true", X_OK) == 0) ? "/bin/true" : "/usr/bin/true";
    char *argv[] = { (char *)true_bin, NULL };

    ar_process_isolation_opts_t iso;
    memset(&iso, 0, sizeof(iso));
    iso.struct_version = AR_PROCESS_ISOLATION_ABI_VERSION;
    iso.struct_size = (uint32_t)sizeof(iso);
    iso.drop_privileges_if_root = 1;

    /* 1. Truncated 64-bit UID (0x100000000UL -> 0 when cast to 32-bit uid_t) */
    iso.uid = 0x100000000UL;
    iso.gid = 61001UL;
    assert(ar_process_spawn_isolated(true_bin, argv, NULL, NULL, 0U, -1, -1, &iso) == -EINVAL);

    /* 2. (uid_t)-1 sentinel value */
    iso.uid = (unsigned long)(uint32_t)-1;
    iso.gid = 61001UL;
    assert(ar_process_spawn_isolated(true_bin, argv, NULL, NULL, 0U, -1, -1, &iso) == -EINVAL);

    /* 3. Truncated 64-bit GID */
    iso.uid = 61001UL;
    iso.gid = 0x100000000UL;
    assert(ar_process_spawn_isolated(true_bin, argv, NULL, NULL, 0U, -1, -1, &iso) == -EINVAL);

    /* 4. (gid_t)-1 sentinel value */
    iso.uid = 61001UL;
    iso.gid = (unsigned long)(uint32_t)-1;
    assert(ar_process_spawn_isolated(true_bin, argv, NULL, NULL, 0U, -1, -1, &iso) == -EINVAL);

    printf("[PASS] test_spawn_isolated_rejects_truncated_uid\n");
}

int main(void) {
    test_uid_gid_determinism();
    test_child_seccomp_ptrace_blocked();
    test_child_seccomp_unshare_blocked();
    test_child_landlock_isolation();
    test_proc_hidepid_helper();
    test_spawn_isolated_end_to_end();
    test_spawn_isolated_rejects_truncated_uid();
    return 0;
}
